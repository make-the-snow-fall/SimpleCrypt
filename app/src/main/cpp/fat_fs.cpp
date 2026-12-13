#include "fat_fs.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>

namespace fat
{
	namespace
	{
		const uint32_t kSlotSize = 32;
		const uint8_t kAttrReadOnly = 0x01;
		const uint8_t kAttrHidden = 0x02;
		const uint8_t kAttrSystem = 0x04;
		const uint8_t kAttrVolumeId = 0x08;
		const uint8_t kAttrDirectory = 0x10;
		const uint8_t kAttrArchive = 0x20;
		const uint8_t kAttrLongName = 0x0F;
		const uint8_t kFreeSlot = 0xE5;
		const uint8_t kEndSlot = 0x00;

		const uint64_t kMaxCachedFatBytes = 64ull * 1024ull * 1024ull;
		const size_t kLruSectorCount = 512;
		
		// Number of adjacent FAT sectors fetched in one device read. Following a
		// cluster chain walks the FAT sequentially, so reading one sector per step
		// costs one USB command per step; 64 sectors is a single SCSI command.
		const uint64_t kFatBlockSectors = 64;

		// Offsets of the 13 UTF-16 code units inside a long name slot.
		const int kLfnCharOffsets[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

		inline uint16_t ReadLe16 (const uint8_t *p)
		{
			return (uint16_t) (p[0] | (p[1] << 8));
		}

		inline uint32_t ReadLe32 (const uint8_t *p)
		{
			return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
		}

		inline void WriteLe16 (uint8_t *p, uint16_t value)
		{
			p[0] = (uint8_t) (value & 0xFF);
			p[1] = (uint8_t) ((value >> 8) & 0xFF);
		}

		inline void WriteLe32 (uint8_t *p, uint32_t value)
		{
			p[0] = (uint8_t) (value & 0xFF);
			p[1] = (uint8_t) ((value >> 8) & 0xFF);
			p[2] = (uint8_t) ((value >> 16) & 0xFF);
			p[3] = (uint8_t) ((value >> 24) & 0xFF);
		}

		bool IsPowerOfTwo (uint32_t value)
		{
			return value != 0 && (value & (value - 1)) == 0;
		}

		// "BASE.EXT" as shown by file managers, honouring the lowercase flags.
		std::string DisplayShortName (const std::vector <uint8_t> &entry)
		{
			std::string base (entry.begin(), entry.begin() + 8);
			std::string ext (entry.begin() + 8, entry.begin() + 11);

			if (entry[12] & 0x08)
			{
				for (size_t i = 0; i < base.size(); i++)
					base[i] = (char) tolower ((unsigned char) base[i]);
			}

			if (entry[12] & 0x10)
			{
				for (size_t i = 0; i < ext.size(); i++)
					ext[i] = (char) tolower ((unsigned char) ext[i]);
			}

			while (!base.empty() && base[base.size() - 1] == ' ')
				base.erase (base.size() - 1);

			while (!ext.empty() && ext[ext.size() - 1] == ' ')
				ext.erase (ext.size() - 1);

			if (ext.empty())
				return base;

			return base + "." + ext;
		}
	}

	FatFs::FatFs (const std::shared_ptr <BlockDevice> &device)
		: device_ (device),
		  mounted_ (false),
		  fatStartSector_ (0),
		  fatSectorCount_ (0),
		  fatFullyCached_ (false),
		  fsInfoSector_ (0),
		  fatMaxCachedSectors_ (kLruSectorCount),
		  nextFreeCluster_ (2)
	{
		info_.type = FatType::Fat32;
		info_.typeName = "FAT32";
		info_.bytesPerSector = 0;
		info_.sectorsPerCluster = 0;
		info_.clusterSize = 0;
		info_.reservedSectors = 0;
		info_.fatCount = 0;
		info_.fatSizeBytes = 0;
		info_.rootEntryCount = 0;
		info_.totalSectors = 0;
		info_.totalClusters = 0;
		info_.dataStartSector = 0;
		info_.rootCluster = 0;
		info_.totalBytes = 0;
	}

	FatFs::~FatFs ()
	{
		try
		{
			Flush ();
		}
		catch (...)
		{
			// Nothing sensible can be done while tearing the filesystem down.
		}
	}

	// --- device helpers -------------------------------------------------------

	void FatFs::ReadDevice (uint64_t offset, void *buffer, size_t length)
	{
		if (offset + length > device_->Size ())
			throw Error ("read beyond the end of the volume data area");

		device_->Read (offset, buffer, length);
	}

	void FatFs::WriteDevice (uint64_t offset, const void *buffer, size_t length)
	{
		if (offset + length > device_->Size ())
			throw Error ("write beyond the end of the volume data area");

		device_->Write (offset, buffer, length);
	}

	uint64_t FatFs::ClusterOffset (uint32_t cluster) const
	{
		if (cluster < 2 || cluster >= info_.totalClusters + 2)
			throw Error ("cluster number out of range");

		return (info_.dataStartSector + (uint64_t) (cluster - 2) * info_.sectorsPerCluster)
			* info_.bytesPerSector;
	}

	// --- mount ----------------------------------------------------------------

	void FatFs::Mount ()
	{
		if (mounted_)
			return;

		if (device_->Size () < 512)
			throw Error ("the volume data area is too small to hold a filesystem");

		uint8_t boot[512];
		ReadDevice (0, boot, sizeof (boot));

		// exFAT and NTFS share the 0x55AA boot signature with FAT, so they are
		// recognised by the OEM name to report something meaningful instead of
		// failing later on a nonsensical BPB.
		if (memcmp (boot + 3, "EXFAT   ", 8) == 0)
			throw Error ("the volume contains exFAT; it is handled by ExFatFs");

		if (memcmp (boot + 3, "NTFS    ", 8) == 0)
			throw Error ("NTFS volumes are not supported");

		if (boot[510] != 0x55 || boot[511] != 0xAA)
			throw Error ("the volume does not contain a FAT filesystem");

		uint32_t bytesPerSector = ReadLe16 (boot + 11);
		uint32_t sectorsPerCluster = boot[13];
		uint32_t reservedSectors = ReadLe16 (boot + 14);
		uint32_t fatCount = boot[16];
		uint32_t rootEntryCount = ReadLe16 (boot + 17);
		uint32_t totalSectors16 = ReadLe16 (boot + 19);
		uint32_t fatSize16 = ReadLe16 (boot + 22);
		uint32_t totalSectors32 = ReadLe32 (boot + 32);

		if (bytesPerSector < 512 || bytesPerSector > 4096 || !IsPowerOfTwo (bytesPerSector))
			throw Error ("unsupported sector size");

		if (!IsPowerOfTwo (sectorsPerCluster))
			throw Error ("unsupported cluster size");

		if (reservedSectors == 0 || fatCount == 0 || fatCount > 4)
			throw Error ("invalid FAT boot sector");

		uint32_t fatSize = fatSize16 != 0 ? fatSize16 : ReadLe32 (boot + 36);
		if (fatSize == 0)
			throw Error ("invalid FAT size");

		uint64_t totalSectors = totalSectors16 != 0 ? totalSectors16 : totalSectors32;
		if (totalSectors == 0)
			throw Error ("invalid total sector count");

		uint64_t deviceSectors = device_->Size () / bytesPerSector;
		if (totalSectors > deviceSectors)
			totalSectors = deviceSectors;

		uint64_t rootDirSectors = ((uint64_t) rootEntryCount * kSlotSize + bytesPerSector - 1) / bytesPerSector;
		uint64_t dataStart = reservedSectors + (uint64_t) fatCount * fatSize + rootDirSectors;

		if (dataStart >= totalSectors)
			throw Error ("invalid FAT boot sector (no data area)");

		uint64_t clusterCount = (totalSectors - dataStart) / sectorsPerCluster;
		if (clusterCount == 0)
			throw Error ("the filesystem has no data clusters");

		FatType type;
		if (clusterCount < 4085)
			type = FatType::Fat12;
		else if (clusterCount < 65525)
			type = FatType::Fat16;
		else
			type = FatType::Fat32;

		uint32_t rootCluster = 2;
		uint32_t fsInfoSector = 0;
		std::string label;

		if (type == FatType::Fat32)
		{
			rootCluster = ReadLe32 (boot + 44);
			fsInfoSector = ReadLe16 (boot + 48);

			if (rootCluster < 2 || rootCluster >= clusterCount + 2)
				throw Error ("invalid FAT32 root cluster");

			label.assign ((const char *) boot + 71, 11);
		}
		else
		{
			label.assign ((const char *) boot + 43, 11);
		}

		while (!label.empty () && (label[label.size () - 1] == ' ' || label[label.size () - 1] == '\0'))
			label.erase (label.size () - 1);

		info_.type = type;
		info_.typeName = type == FatType::Fat12 ? "FAT12" : (type == FatType::Fat16 ? "FAT16" : "FAT32");
		info_.volumeLabel = label;
		info_.bytesPerSector = bytesPerSector;
		info_.sectorsPerCluster = sectorsPerCluster;
		info_.clusterSize = bytesPerSector * sectorsPerCluster;
		info_.reservedSectors = reservedSectors;
		info_.fatCount = fatCount;
		info_.fatSizeBytes = (uint64_t) fatSize * bytesPerSector;
		info_.rootEntryCount = rootEntryCount;
		info_.totalSectors = totalSectors;
		info_.totalClusters = clusterCount;
		info_.dataStartSector = dataStart;
		info_.rootCluster = rootCluster;
		info_.totalBytes = clusterCount * info_.clusterSize;

		fatStartSector_ = reservedSectors;
		fatSectorCount_ = fatSize;
		fsInfoSector_ = fsInfoSector;
		fatFullyCached_ = info_.fatSizeBytes <= kMaxCachedFatBytes;
		fatMaxCachedSectors_ = fatFullyCached_ ? (size_t) fatSize : kLruSectorCount;
		nextFreeCluster_ = 2;

		mounted_ = true;
	}

	// --- FAT table ------------------------------------------------------------

	std::vector <uint8_t> FatFs::LoadFatSector (uint64_t sectorIndex)
	{
		if (sectorIndex >= fatSectorCount_)
			throw Error ("FAT sector index out of range");

		std::map <uint64_t, std::vector <uint8_t> >::iterator it = fatCache_.find (sectorIndex);
		if (it != fatCache_.end ())
		{
			if (!fatFullyCached_)
			{
				std::deque <uint64_t>::iterator pos =
					std::find (fatLru_.begin (), fatLru_.end (), sectorIndex);
				if (pos != fatLru_.end ())
					fatLru_.erase (pos);
	
				fatLru_.push_back (sectorIndex);
			}
	
			return it->second;
		}
	
		// Fetch a whole block of adjacent sectors so that a sequential walk of the
		// cluster chain does not turn into one device read per step.
		uint64_t blockStart = (sectorIndex / kFatBlockSectors) * kFatBlockSectors;
		uint64_t blockCount = std::min (kFatBlockSectors, fatSectorCount_ - blockStart);
	
		// Make room for the whole block before reading it.
		while (!fatFullyCached_ && fatCache_.size () + blockCount > fatMaxCachedSectors_
			&& !fatLru_.empty ())
		{
			uint64_t victim = fatLru_.front ();
			fatLru_.pop_front ();
	
			std::map <uint64_t, std::vector <uint8_t> >::iterator victimIt = fatCache_.find (victim);
			if (victimIt == fatCache_.end ())
				continue;
	
			if (fatDirty_.count (victim) != 0)
			{
				for (uint32_t copy = 0; copy < info_.fatCount; copy++)
				{
					uint64_t target = fatStartSector_ + (uint64_t) copy * fatSectorCount_ + victim;
					WriteDevice (target * info_.bytesPerSector, victimIt->second.data (),
						victimIt->second.size ());
				}
	
				fatDirty_.erase (victim);
			}
	
			fatCache_.erase (victimIt);
		}
	
		std::vector <uint8_t> block ((size_t) (blockCount * info_.bytesPerSector));
		ReadDevice ((fatStartSector_ + blockStart) * info_.bytesPerSector, block.data (), block.size ());
	
		for (uint64_t i = 0; i < blockCount; i++)
		{
			uint64_t index = blockStart + i;
	
			fatCache_[index] = std::vector <uint8_t> (
				block.begin () + (size_t) (i * info_.bytesPerSector),
				block.begin () + (size_t) ((i + 1) * info_.bytesPerSector));
	
			if (!fatFullyCached_)
				fatLru_.push_back (index);
		}
	
		return fatCache_[sectorIndex];
	}

	void FatFs::StoreFatSector (uint64_t sectorIndex, const std::vector <uint8_t> &data)
	{
		if (sectorIndex >= fatSectorCount_)
			throw Error ("FAT sector index out of range");

		fatCache_[sectorIndex] = data;
		fatDirty_.insert (sectorIndex);

		if (!fatFullyCached_)
		{
			std::deque <uint64_t>::iterator pos = std::find (fatLru_.begin (), fatLru_.end (), sectorIndex);
			if (pos != fatLru_.end ())
				fatLru_.erase (pos);

			fatLru_.push_back (sectorIndex);
		}
	}

	void FatFs::FatRead (uint64_t offset, uint8_t *buffer, size_t length)
	{
		while (length > 0)
		{
			uint64_t sectorIndex = offset / info_.bytesPerSector;
			size_t offsetInSector = (size_t) (offset % info_.bytesPerSector);
			size_t chunk = info_.bytesPerSector - offsetInSector;

			if (chunk > length)
				chunk = length;

			std::vector <uint8_t> sector = LoadFatSector (sectorIndex);
			memcpy (buffer, sector.data () + offsetInSector, chunk);

			buffer += chunk;
			offset += chunk;
			length -= chunk;
		}
	}

	void FatFs::FatWrite (uint64_t offset, const uint8_t *buffer, size_t length)
	{
		while (length > 0)
		{
			uint64_t sectorIndex = offset / info_.bytesPerSector;
			size_t offsetInSector = (size_t) (offset % info_.bytesPerSector);
			size_t chunk = info_.bytesPerSector - offsetInSector;

			if (chunk > length)
				chunk = length;

			std::vector <uint8_t> sector = LoadFatSector (sectorIndex);
			memcpy (sector.data () + offsetInSector, buffer, chunk);
			StoreFatSector (sectorIndex, sector);

			buffer += chunk;
			offset += chunk;
			length -= chunk;
		}
	}

	void FatFs::FlushFat ()
	{
		for (std::set <uint64_t>::iterator it = fatDirty_.begin (); it != fatDirty_.end (); ++it)
		{
			uint64_t sectorIndex = *it;
			std::map <uint64_t, std::vector <uint8_t> >::iterator cached = fatCache_.find (sectorIndex);

			if (cached == fatCache_.end ())
				continue;

			for (uint32_t copy = 0; copy < info_.fatCount; copy++)
			{
				uint64_t target = fatStartSector_ + (uint64_t) copy * fatSectorCount_ + sectorIndex;
				WriteDevice (target * info_.bytesPerSector, cached->second.data (), cached->second.size ());
			}
		}

		fatDirty_.clear ();
	}

	uint32_t FatFs::FatGet (uint32_t cluster)
	{
		if (cluster < 2 || cluster >= info_.totalClusters + 2)
			throw Error ("cluster number out of range");

		uint64_t offset;
		uint8_t buffer[4];

		switch (info_.type)
		{
		case FatType::Fat12:
			offset = (uint64_t) cluster + cluster / 2;
			FatRead (offset, buffer, 2);
			{
				uint16_t raw = ReadLe16 (buffer);
				return (cluster & 1) ? (uint32_t) (raw >> 4) : (uint32_t) (raw & 0x0FFF);
			}

		case FatType::Fat16:
			offset = (uint64_t) cluster * 2;
			FatRead (offset, buffer, 2);
			return ReadLe16 (buffer);

		default:
			offset = (uint64_t) cluster * 4;
			FatRead (offset, buffer, 4);
			return ReadLe32 (buffer) & 0x0FFFFFFF;
		}
	}

	void FatFs::FatSet (uint32_t cluster, uint32_t value)
	{
		if (cluster < 2 || cluster >= info_.totalClusters + 2)
			throw Error ("cluster number out of range");

		uint8_t buffer[4];

		switch (info_.type)
		{
		case FatType::Fat12:
		{
			uint64_t offset = (uint64_t) cluster + cluster / 2;
			FatRead (offset, buffer, 2);

			uint16_t raw = ReadLe16 (buffer);
			if (cluster & 1)
				raw = (uint16_t) ((raw & 0x000F) | ((value & 0x0FFF) << 4));
			else
				raw = (uint16_t) ((raw & 0xF000) | (value & 0x0FFF));

			WriteLe16 (buffer, raw);
			FatWrite (offset, buffer, 2);
			break;
		}

		case FatType::Fat16:
		{
			uint64_t offset = (uint64_t) cluster * 2;
			WriteLe16 (buffer, (uint16_t) (value & 0xFFFF));
			FatWrite (offset, buffer, 2);
			break;
		}

		default:
		{
			uint64_t offset = (uint64_t) cluster * 4;
			FatRead (offset, buffer, 4);

			uint32_t raw = ReadLe32 (buffer);
			raw = (raw & 0xF0000000) | (value & 0x0FFFFFFF);

			WriteLe32 (buffer, raw);
			FatWrite (offset, buffer, 4);
			break;
		}
		}
	}

	bool FatFs::IsEndOfChain (uint32_t value) const
	{
		switch (info_.type)
		{
		case FatType::Fat12: return value >= 0xFF8;
		case FatType::Fat16: return value >= 0xFFF8;
		default: return value >= 0x0FFFFFF8;
		}
	}

	bool FatFs::IsBadCluster (uint32_t value) const
	{
		switch (info_.type)
		{
		case FatType::Fat12: return value == 0xFF7;
		case FatType::Fat16: return value == 0xFFF7;
		default: return value == 0x0FFFFFF7;
		}
	}

	bool FatFs::IsFreeCluster (uint32_t value) const
	{
		return value == 0;
	}

	uint32_t FatFs::AllocateCluster (uint32_t previousCluster)
	{
		uint32_t maxCluster = (uint32_t) (info_.totalClusters + 2);
		uint32_t start = nextFreeCluster_ < 2 ? 2 : nextFreeCluster_;

		uint64_t cachedSector = (uint64_t) -1;
		std::vector <uint8_t> sector;

		for (uint32_t scanned = 0; scanned < maxCluster; scanned++)
		{
			uint32_t cluster = start + scanned;
			if (cluster >= maxCluster)
				cluster = 2 + (cluster - maxCluster);

			uint64_t offset;
			uint32_t width;

			switch (info_.type)
			{
			case FatType::Fat12:
				offset = (uint64_t) cluster + cluster / 2;
				width = 2;
				break;
			case FatType::Fat16:
				offset = (uint64_t) cluster * 2;
				width = 2;
				break;
			default:
				offset = (uint64_t) cluster * 4;
				width = 4;
				break;
			}

			uint64_t sectorIndex = offset / info_.bytesPerSector;
			size_t offsetInSector = (size_t) (offset % info_.bytesPerSector);

			uint8_t raw[4];

			if (offsetInSector + width <= info_.bytesPerSector)
			{
				if (sectorIndex != cachedSector)
				{
					sector = LoadFatSector (sectorIndex);
					cachedSector = sectorIndex;
				}

				memcpy (raw, sector.data () + offsetInSector, width);
			}
			else
			{
				FatRead (offset, raw, width);
			}

			uint32_t value;
			if (info_.type == FatType::Fat12)
			{
				uint16_t pair = ReadLe16 (raw);
				value = (cluster & 1) ? (uint32_t) (pair >> 4) : (uint32_t) (pair & 0x0FFF);
			}
			else if (info_.type == FatType::Fat16)
			{
				value = ReadLe16 (raw);
			}
			else
			{
				value = ReadLe32 (raw) & 0x0FFFFFFF;
			}

			if (IsFreeCluster (value))
			{
				uint32_t endOfChain = info_.type == FatType::Fat12 ? 0xFFF
					: (info_.type == FatType::Fat16 ? 0xFFFF : 0x0FFFFFFF);

				FatSet (cluster, endOfChain);

				if (previousCluster != 0)
					FatSet (previousCluster, cluster);

				ZeroCluster (cluster);
				nextFreeCluster_ = cluster + 1;

				return cluster;
			}
		}

		throw Error ("no free space left in the container");
	}

	void FatFs::FreeChain (uint32_t firstCluster)
	{
		if (firstCluster < 2)
			return;

		std::vector <uint32_t> chain = ReadChain (firstCluster);

		for (size_t i = 0; i < chain.size (); i++)
			FatSet (chain[i], 0);
	}

	std::vector <uint32_t> FatFs::ReadChain (uint32_t firstCluster)
	{
		std::vector <uint32_t> chain;

		uint32_t cluster = firstCluster;
		uint64_t guard = 0;

		while (cluster >= 2 && cluster < info_.totalClusters + 2 && !IsEndOfChain (cluster))
		{
			if (IsBadCluster (cluster))
				break;

			chain.push_back (cluster);

			if (++guard > info_.totalClusters)
				throw Error ("corrupted cluster chain");

			uint32_t next = FatGet (cluster);

			if (next == cluster)
				break;

			cluster = next;
		}

		return chain;
	}

	void FatFs::ZeroCluster (uint32_t cluster)
	{
		std::vector <uint8_t> zeros (info_.clusterSize, 0);
		WriteDevice (ClusterOffset (cluster), zeros.data (), zeros.size ());
	}

	// --- directories ----------------------------------------------------------

	FatFs::DirLocation FatFs::RootLocation () const
	{
		DirLocation location;
		location.isRoot = true;
		location.firstCluster = info_.rootCluster;
		location.fixedStartSector = fatStartSector_ + (uint64_t) info_.fatCount * fatSectorCount_;
		location.fixedSectorCount = (uint32_t) (((uint64_t) info_.rootEntryCount * kSlotSize
			+ info_.bytesPerSector - 1) / info_.bytesPerSector);

		if (info_.type == FatType::Fat32)
		{
			location.fixedStartSector = 0;
			location.fixedSectorCount = 0;
		}

		return location;
	}

	std::vector <FatFs::RawSlot> FatFs::ReadSlots (const DirLocation &dir)
	{
		std::vector <RawSlot> slots;

		if (dir.isRoot && info_.type != FatType::Fat32)
		{
			uint64_t length = (uint64_t) dir.fixedSectorCount * info_.bytesPerSector;
			std::vector <uint8_t> data ((size_t) length);
			ReadDevice (dir.fixedStartSector * info_.bytesPerSector, data.data (), data.size ());

			for (size_t offset = 0; offset + kSlotSize <= data.size (); offset += kSlotSize)
			{
				RawSlot slot;
				slot.bytes.assign (data.begin () + offset, data.begin () + offset + kSlotSize);
				slot.sector = dir.fixedStartSector + offset / info_.bytesPerSector;
				slot.offsetInSector = offset % info_.bytesPerSector;
				slots.push_back (slot);
			}

			return slots;
		}

		std::vector <uint32_t> chain = ReadChain (dir.firstCluster);

		for (size_t i = 0; i < chain.size (); i++)
		{
			uint64_t clusterStart = ClusterOffset (chain[i]);
			std::vector <uint8_t> data (info_.clusterSize);
			ReadDevice (clusterStart, data.data (), data.size ());

			for (size_t offset = 0; offset + kSlotSize <= data.size (); offset += kSlotSize)
			{
				RawSlot slot;
				slot.bytes.assign (data.begin () + offset, data.begin () + offset + kSlotSize);
				slot.sector = (clusterStart + offset) / info_.bytesPerSector;
				slot.offsetInSector = (size_t) ((clusterStart + offset) % info_.bytesPerSector);
				slots.push_back (slot);
			}
		}

		return slots;
	}

	void FatFs::WriteSlot (const RawSlot &slot)
	{
		WriteDevice (slot.sector * info_.bytesPerSector + slot.offsetInSector,
			slot.bytes.data (), slot.bytes.size ());
	}

	std::vector <FatFs::FoundEntry> FatFs::DecodeSlots (const std::vector <RawSlot> &slots)
	{
		struct Pending
		{
			size_t index;
			uint8_t sequence;
			std::vector <uint16_t> chars;
		};

		std::vector <FoundEntry> result;
		std::vector <Pending> pending;

		for (size_t i = 0; i < slots.size (); i++)
		{
			const std::vector <uint8_t> &bytes = slots[i].bytes;

			if (bytes[0] == kEndSlot)
				break;

			if (bytes[0] == kFreeSlot)
			{
				pending.clear ();
				continue;
			}

			uint8_t attributes = bytes[11];

			if ((attributes & kAttrLongName) == kAttrLongName)
			{
				Pending part;
				part.index = i;
				part.sequence = (uint8_t) (bytes[0] & 0x3F);

				for (int k = 0; k < 13; k++)
					part.chars.push_back (ReadLe16 (bytes.data () + kLfnCharOffsets[k]));

				pending.push_back (part);
				continue;
			}

			FoundEntry entry;
			entry.shortIndex = i;
			entry.shortEntry = bytes;

			if (!pending.empty ())
			{
				std::sort (pending.begin (), pending.end (),
					[] (const Pending &a, const Pending &b) { return a.sequence > b.sequence; });

				std::vector <uint16_t> chars;

				for (size_t p = 0; p < pending.size (); p++)
					chars.insert (chars.end (), pending[p].chars.begin (), pending[p].chars.end ());

				for (size_t c = 0; c < chars.size (); c++)
				{
					if (chars[c] == 0x0000)
					{
						chars.resize (c);
						break;
					}
				}

				entry.name = Utf16ToUtf8 (chars);
				entry.firstIndex = pending[pending.size () - 1].index;

				for (size_t p = 0; p < pending.size (); p++)
					entry.firstIndex = std::min (entry.firstIndex, pending[p].index);

				entry.slotCount = i - entry.firstIndex + 1;
			}
			else
			{
				entry.name = DisplayShortName (bytes);
				entry.firstIndex = i;
				entry.slotCount = 1;
			}

			if ((attributes & kAttrVolumeId) == 0)
				result.push_back (entry);

			pending.clear ();
		}

		return result;
	}

	FatFs::FoundEntry FatFs::FindInSlots (const std::vector <RawSlot> &slots, const std::string &name)
	{
		std::vector <FoundEntry> entries = DecodeSlots (slots);

		for (size_t i = 0; i < entries.size (); i++)
		{
			if (EqualsIgnoreCase (entries[i].name, name))
				return entries[i];
		}

		throw Error ("entry not found: " + name);
	}

	std::vector <std::string> FatFs::ShortNamesOf (const std::vector <FoundEntry> &entries)
	{
		std::vector <std::string> names;

		for (size_t i = 0; i < entries.size (); i++)
			names.push_back (ShortNameFromEntry (entries[i].shortEntry));

		return names;
	}

	std::string FatFs::ShortNameFromEntry (const std::vector <uint8_t> &shortEntry)
	{
		std::string name (shortEntry.begin (), shortEntry.begin () + 11);

		for (size_t i = 0; i < name.size (); i++)
			name[i] = (char) toupper ((unsigned char) name[i]);

		return name;
	}

	std::string FatFs::SanitizeShortPart (const std::string &value)
	{
		static const std::string allowed = "!#$%&'()-@^_`{}~";

		std::string result;

		for (size_t i = 0; i < value.size (); i++)
		{
			char c = (char) toupper ((unsigned char) value[i]);

			if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || allowed.find (c) != std::string::npos)
				result.push_back (c);
			else
				result.push_back ('_');
		}

		return result;
	}

	std::string FatFs::GenerateShortName (const std::string &name,
		const std::vector <std::string> &existingShortNames)
	{
		std::string base = name;
		std::string extension;

		size_t dot = name.find_last_of ('.');
		if (dot != std::string::npos && dot > 0 && dot + 1 < name.size ())
		{
			base = name.substr (0, dot);
			extension = name.substr (dot + 1);
		}

		base = SanitizeShortPart (base);
		extension = SanitizeShortPart (extension);

		if (base.empty ())
			base = "FILE";

		if (extension.size () > 3)
			extension = extension.substr (0, 3);

		for (int n = 1; n < 1000; n++)
		{
			std::string suffix = "~" + std::to_string (n);
			std::string candidate = base;

			if (candidate.size () + suffix.size () > 8)
				candidate = candidate.substr (0, 8 - suffix.size ());

			candidate += suffix;

			std::string full = candidate + std::string (8 - candidate.size (), ' ')
				+ extension + std::string (3 - extension.size (), ' ');

			bool clash = false;

			for (size_t i = 0; i < existingShortNames.size (); i++)
			{
				if (EqualsIgnoreCase (existingShortNames[i], full))
				{
					clash = true;
					break;
				}
			}

			if (!clash)
				return full;
		}

		throw Error ("unable to generate a unique short file name");
	}

	uint8_t FatFs::ShortNameChecksum (const uint8_t *shortName)
	{
		uint8_t sum = 0;

		for (int i = 0; i < 11; i++)
			sum = (uint8_t) (((sum & 1) ? 0x80 : 0) + (sum >> 1) + shortName[i]);

		return sum;
	}

	std::vector <std::vector <uint8_t> > FatFs::BuildEntrySlots (const std::string &name,
		const std::vector <std::string> &existingShortNames, uint8_t attributes,
		uint32_t firstCluster, uint64_t fileSize)
	{
		std::vector <uint16_t> utf16 = Utf8ToUtf16 (name);
		size_t lfnCount = (utf16.size () + 12) / 13;

		if (lfnCount == 0)
			lfnCount = 1;

		std::string shortName = GenerateShortName (name, existingShortNames);

		uint8_t shortNameBytes[11];
		for (int i = 0; i < 11; i++)
			shortNameBytes[i] = (uint8_t) shortName[i];

		uint8_t checksum = ShortNameChecksum (shortNameBytes);

		std::vector <std::vector <uint8_t> > slots;

		for (size_t i = 0; i < lfnCount; i++)
		{
			std::vector <uint8_t> slot (kSlotSize, 0);
			size_t sequence = lfnCount - i;

			slot[0] = (uint8_t) (sequence | (i == 0 ? 0x40 : 0));
			slot[11] = kAttrLongName;
			slot[12] = 0;
			slot[13] = checksum;

			for (int k = 0; k < 13; k++)
			{
				size_t index = i * 13 + (size_t) k;
				uint16_t value;

				if (index < utf16.size ())
					value = utf16[index];
				else if (index == utf16.size ())
					value = 0x0000;
				else
					value = 0xFFFF;

				WriteLe16 (slot.data () + kLfnCharOffsets[k], value);
			}

			WriteLe16 (slot.data () + 26, 0);
			slots.push_back (slot);
		}

		std::vector <uint8_t> shortEntry (kSlotSize, 0);
		memcpy (shortEntry.data (), shortNameBytes, 11);
		shortEntry[11] = attributes;
		shortEntry[12] = 0;

		uint16_t date = 0;
		uint16_t time = 0;
		UnixToFatTime (Now (), date, time);

		shortEntry[13] = 0;
		WriteLe16 (shortEntry.data () + 14, time);
		WriteLe16 (shortEntry.data () + 16, date);
		WriteLe16 (shortEntry.data () + 18, date);
		WriteLe16 (shortEntry.data () + 20, (uint16_t) ((firstCluster >> 16) & 0xFFFF));
		WriteLe16 (shortEntry.data () + 22, time);
		WriteLe16 (shortEntry.data () + 24, date);
		WriteLe16 (shortEntry.data () + 26, (uint16_t) (firstCluster & 0xFFFF));
		WriteLe32 (shortEntry.data () + 28, (uint32_t) fileSize);

		slots.push_back (shortEntry);

		return slots;
	}

	void FatFs::ExtendDirectory (const DirLocation &dir, std::vector <RawSlot> &slots)
	{
		if (dir.isRoot && info_.type != FatType::Fat32)
			throw Error ("the root directory is full");

		if (dir.firstCluster < 2)
			throw Error ("cannot extend a directory without a cluster");

		std::vector <uint32_t> chain = ReadChain (dir.firstCluster);

		if (chain.empty ())
			throw Error ("corrupted directory cluster chain");

		uint32_t lastCluster = chain[chain.size () - 1];
		uint32_t newCluster = AllocateCluster (lastCluster);

		uint64_t clusterStart = ClusterOffset (newCluster);
		std::vector <uint8_t> data (info_.clusterSize, 0);
		ReadDevice (clusterStart, data.data (), data.size ());

		for (size_t offset = 0; offset + kSlotSize <= data.size (); offset += kSlotSize)
		{
			RawSlot slot;
			slot.bytes.assign (data.begin () + offset, data.begin () + offset + kSlotSize);
			slot.sector = (clusterStart + offset) / info_.bytesPerSector;
			slot.offsetInSector = (size_t) ((clusterStart + offset) % info_.bytesPerSector);
			slots.push_back (slot);
		}
	}

	void FatFs::AppendEntry (const DirLocation &dir, const std::string &name, uint8_t attributes,
		uint32_t firstCluster, uint64_t fileSize)
	{
		for (int attempt = 0; attempt < 32; attempt++)
		{
			std::vector <RawSlot> slots = ReadSlots (dir);
			std::vector <FoundEntry> entries = DecodeSlots (slots);

			for (size_t i = 0; i < entries.size (); i++)
			{
				if (EqualsIgnoreCase (entries[i].name, name))
					throw Error ("an entry with this name already exists: " + name);
			}

			std::vector <std::vector <uint8_t> > newSlots = BuildEntrySlots (name,
				ShortNamesOf (entries), attributes, firstCluster, fileSize);

			size_t needed = newSlots.size ();

			size_t endIndex = slots.size ();
			for (size_t i = 0; i < slots.size (); i++)
			{
				if (slots[i].bytes[0] == kEndSlot)
				{
					endIndex = i;
					break;
				}
			}

			// A new entry must start at or before the end marker, otherwise it
			// would be invisible to readers, and one slot must stay free behind
			// it so that a fresh end marker can be written.
			for (size_t i = 0; i <= endIndex && i + needed < slots.size (); i++)
			{
				bool usable = true;

				for (size_t k = 0; k < needed; k++)
				{
					uint8_t marker = slots[i + k].bytes[0];

					if (marker != kFreeSlot && marker != kEndSlot)
					{
						usable = false;
						break;
					}
				}

				if (!usable)
					continue;

				for (size_t k = 0; k < needed; k++)
				{
					RawSlot slot = slots[i + k];
					slot.bytes = newSlots[k];
					WriteSlot (slot);
				}

				size_t after = i + needed;

				if (after > endIndex && after < slots.size ())
				{
					RawSlot terminator = slots[after];
					terminator.bytes.assign (kSlotSize, 0);
					WriteSlot (terminator);
				}

				return;
			}

			ExtendDirectory (dir, slots);
		}

		throw Error ("the directory is full");
	}

	void FatFs::UpdateEntry (const DirLocation &dir, const std::string &name,
		const std::vector <uint8_t> &shortEntry)
	{
		std::vector <RawSlot> slots = ReadSlots (dir);
		FoundEntry entry = FindInSlots (slots, name);

		RawSlot slot = slots[entry.shortIndex];
		slot.bytes = shortEntry;
		WriteSlot (slot);
	}

	void FatFs::RemoveEntry (const DirLocation &dir, const std::string &name)
	{
		std::vector <RawSlot> slots = ReadSlots (dir);
		FoundEntry entry = FindInSlots (slots, name);

		for (size_t i = entry.firstIndex; i <= entry.shortIndex; i++)
		{
			RawSlot slot = slots[i];
			slot.bytes[0] = kFreeSlot;
			WriteSlot (slot);
		}
	}

	DirEntry FatFs::ToDirEntry (const FoundEntry &entry) const
	{
		const std::vector <uint8_t> &bytes = entry.shortEntry;

		DirEntry result;
		result.name = entry.name;
		result.isDirectory = (bytes[11] & kAttrDirectory) != 0;
		result.isReadOnly = (bytes[11] & kAttrReadOnly) != 0;
		result.isHidden = (bytes[11] & kAttrHidden) != 0;
		result.isSystem = (bytes[11] & kAttrSystem) != 0;
		result.firstCluster = ((uint32_t) ReadLe16 (bytes.data () + 20) << 16) | ReadLe16 (bytes.data () + 26);
		result.size = result.isDirectory ? 0 : ReadLe32 (bytes.data () + 28);
		result.createdTime = FatTimeToUnix (ReadLe16 (bytes.data () + 16), ReadLe16 (bytes.data () + 14), bytes[13]);
		result.modifiedTime = FatTimeToUnix (ReadLe16 (bytes.data () + 24), ReadLe16 (bytes.data () + 22), 0);
		result.accessedTime = FatTimeToUnix (ReadLe16 (bytes.data () + 18), 0, 0);

		return result;
	}

	// --- path helpers ---------------------------------------------------------

	std::vector <std::string> FatFs::SplitPath (const std::string &path)
	{
		std::vector <std::string> parts;
		std::string current;

		for (size_t i = 0; i < path.size (); i++)
		{
			char c = path[i];

			if (c == '/' || c == '\\')
			{
				if (!current.empty ())
				{
					parts.push_back (current);
					current.clear ();
				}
			}
			else
			{
				current.push_back (c);
			}
		}

		if (!current.empty ())
			parts.push_back (current);

		return parts;
	}

	std::string FatFs::JoinPath (const std::string &dir, const std::string &name)
	{
		if (dir.empty () || dir == "/")
			return "/" + name;

		if (dir[dir.size () - 1] == '/')
			return dir + name;

		return dir + "/" + name;
	}

	std::string FatFs::ParentPath (const std::string &path)
	{
		std::vector <std::string> parts = SplitPath (path);

		if (parts.empty ())
			return "/";

		parts.pop_back ();

		if (parts.empty ())
			return "/";

		std::string result;

		for (size_t i = 0; i < parts.size (); i++)
			result += "/" + parts[i];

		return result;
	}

	std::string FatFs::BaseName (const std::string &path)
	{
		std::vector <std::string> parts = SplitPath (path);

		if (parts.empty ())
			return "";

		return parts[parts.size () - 1];
	}

	std::string FatFs::ToUpperAscii (const std::string &value)
	{
		std::string result = value;

		for (size_t i = 0; i < result.size (); i++)
			result[i] = (char) toupper ((unsigned char) result[i]);

		return result;
	}

	bool FatFs::EqualsIgnoreCase (const std::string &a, const std::string &b)
	{
		if (a.size () != b.size ())
			return false;

		for (size_t i = 0; i < a.size (); i++)
		{
			if (tolower ((unsigned char) a[i]) != tolower ((unsigned char) b[i]))
				return false;
		}

		return true;
	}

	FatFs::DirLocation FatFs::ResolveDirectory (const std::string &path)
	{
		DirLocation location = RootLocation ();
		std::vector <std::string> parts = SplitPath (path);

		for (size_t i = 0; i < parts.size (); i++)
		{
			std::vector <RawSlot> slots = ReadSlots (location);
			FoundEntry entry = FindInSlots (slots, parts[i]);

			if ((entry.shortEntry[11] & kAttrDirectory) == 0)
				throw Error ("not a directory: " + parts[i]);

			if (entry.shortEntry[0] == '.')
				continue;

			location.isRoot = false;
			location.firstCluster = ((uint32_t) ReadLe16 (entry.shortEntry.data () + 20) << 16)
				| ReadLe16 (entry.shortEntry.data () + 26);
			location.fixedStartSector = 0;
			location.fixedSectorCount = 0;
		}

		return location;
	}

	// --- public API -----------------------------------------------------------

	std::vector <DirEntry> FatFs::ListDirectory (const std::string &path)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		DirLocation location = ResolveDirectory (path);
		std::vector <RawSlot> slots = ReadSlots (location);
		std::vector <FoundEntry> entries = DecodeSlots (slots);

		std::vector <DirEntry> result;

		for (size_t i = 0; i < entries.size (); i++)
		{
			const std::vector <uint8_t> &bytes = entries[i].shortEntry;

			if (bytes[0] == '.')
				continue;

			result.push_back (ToDirEntry (entries[i]));
		}

		return result;
	}

	DirEntry FatFs::Stat (const std::string &path)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::vector <std::string> parts = SplitPath (path);

		if (parts.empty ())
		{
			DirEntry root;
			root.name = "/";
			root.isDirectory = true;
			root.isReadOnly = false;
			root.isHidden = false;
			root.isSystem = false;
			root.size = 0;
			root.firstCluster = info_.rootCluster;
			root.modifiedTime = 0;
			root.createdTime = 0;
			root.accessedTime = 0;

			return root;
		}

		std::string parent = ParentPath (path);
		std::string name = BaseName (path);

		DirLocation location = ResolveDirectory (parent);
		std::vector <RawSlot> slots = ReadSlots (location);
		FoundEntry entry = FindInSlots (slots, name);

		return ToDirEntry (entry);
	}

	bool FatFs::Exists (const std::string &path)
	{
		try
		{
			Stat (path);
			return true;
		}
		catch (const Error &)
		{
			return false;
		}
	}

	void FatFs::CreateFile (const std::string &path)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::string parent = ParentPath (path);
		std::string name = BaseName (path);

		if (name.empty ())
			throw Error ("invalid file name");

		DirLocation location = ResolveDirectory (parent);
		AppendEntry (location, name, kAttrArchive, 0, 0);
	}

	void FatFs::CreateDirectory (const std::string &path)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::string parent = ParentPath (path);
		std::string name = BaseName (path);

		if (name.empty ())
			throw Error ("invalid directory name");

		DirLocation parentLocation = ResolveDirectory (parent);

		uint32_t cluster = AllocateCluster (0);
		uint64_t clusterStart = ClusterOffset (cluster);

		uint32_t parentCluster = parentLocation.isRoot ? 0 : parentLocation.firstCluster;

		uint16_t date = 0;
		uint16_t time = 0;
		UnixToFatTime (Now (), date, time);

		std::vector <uint8_t> dotEntry (kSlotSize, 0);
		memset (dotEntry.data (), ' ', 11);
		dotEntry[0] = '.';
		dotEntry[11] = kAttrDirectory;
		WriteLe16 (dotEntry.data () + 14, time);
		WriteLe16 (dotEntry.data () + 16, date);
		WriteLe16 (dotEntry.data () + 18, date);
		WriteLe16 (dotEntry.data () + 20, (uint16_t) ((cluster >> 16) & 0xFFFF));
		WriteLe16 (dotEntry.data () + 22, time);
		WriteLe16 (dotEntry.data () + 24, date);
		WriteLe16 (dotEntry.data () + 26, (uint16_t) (cluster & 0xFFFF));

		std::vector <uint8_t> dotDotEntry = dotEntry;
		dotDotEntry[1] = '.';
		WriteLe16 (dotDotEntry.data () + 20, (uint16_t) ((parentCluster >> 16) & 0xFFFF));
		WriteLe16 (dotDotEntry.data () + 26, (uint16_t) (parentCluster & 0xFFFF));

		WriteDevice (clusterStart, dotEntry.data (), dotEntry.size ());
		WriteDevice (clusterStart + kSlotSize, dotDotEntry.data (), dotDotEntry.size ());

		AppendEntry (parentLocation, name, kAttrDirectory, cluster, 0);
	}

	void FatFs::Delete (const std::string &path, bool recursive)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::string parent = ParentPath (path);
		std::string name = BaseName (path);

		if (name.empty ())
			throw Error ("refusing to delete the root directory");

		DirLocation location = ResolveDirectory (parent);
		std::vector <RawSlot> slots = ReadSlots (location);
		FoundEntry entry = FindInSlots (slots, name);

		bool isDirectory = (entry.shortEntry[11] & kAttrDirectory) != 0;

		if (isDirectory)
		{
			std::vector <DirEntry> children = ListDirectory (path);

			if (!children.empty ())
			{
				if (!recursive)
					throw Error ("the directory is not empty");

				for (size_t i = 0; i < children.size (); i++)
					Delete (JoinPath (path, children[i].name), true);
			}
		}

		uint32_t firstCluster = ((uint32_t) ReadLe16 (entry.shortEntry.data () + 20) << 16)
			| ReadLe16 (entry.shortEntry.data () + 26);

		FreeChain (firstCluster);
		RemoveEntry (location, name);
	}

	void FatFs::Rename (const std::string &from, const std::string &to)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::string sourceParent = ParentPath (from);
		std::string sourceName = BaseName (from);
		std::string targetParent = ParentPath (to);
		std::string targetName = BaseName (to);

		if (sourceName.empty () || targetName.empty ())
			throw Error ("invalid name");

		DirLocation sourceLocation = ResolveDirectory (sourceParent);
		DirLocation targetLocation = ResolveDirectory (targetParent);

		std::vector <RawSlot> sourceSlots = ReadSlots (sourceLocation);
		FoundEntry sourceEntry = FindInSlots (sourceSlots, sourceName);

		std::vector <RawSlot> targetSlots = ReadSlots (targetLocation);
		std::vector <FoundEntry> targetEntries = DecodeSlots (targetSlots);

		for (size_t i = 0; i < targetEntries.size (); i++)
		{
			if (EqualsIgnoreCase (targetEntries[i].name, targetName))
				throw Error ("an entry with this name already exists: " + targetName);
		}

		uint32_t firstCluster = ((uint32_t) ReadLe16 (sourceEntry.shortEntry.data () + 20) << 16)
			| ReadLe16 (sourceEntry.shortEntry.data () + 26);
		uint64_t fileSize = ReadLe32 (sourceEntry.shortEntry.data () + 28);
		uint8_t attributes = sourceEntry.shortEntry[11];

		std::vector <std::vector <uint8_t> > newSlots = BuildEntrySlots (targetName,
			ShortNamesOf (targetEntries), attributes, firstCluster, fileSize);

		// Preserve the original timestamps.
		std::vector <uint8_t> &newShortEntry = newSlots[newSlots.size () - 1];

		for (size_t i = 13; i < 28; i++)
			newShortEntry[i] = sourceEntry.shortEntry[i];

		AppendEntry (targetLocation, targetName, attributes, firstCluster, fileSize);

		// Rewrite the freshly appended entry with the preserved metadata.
		std::vector <RawSlot> updatedSlots = ReadSlots (targetLocation);
		FoundEntry appended = FindInSlots (updatedSlots, targetName);

		RawSlot slot = updatedSlots[appended.shortIndex];
		slot.bytes = newShortEntry;
		WriteSlot (slot);

		RemoveEntry (sourceLocation, sourceName);

		bool isDirectory = (attributes & kAttrDirectory) != 0;
		bool movedToAnotherParent = !EqualsIgnoreCase (sourceParent, targetParent);

		if (isDirectory && movedToAnotherParent && firstCluster >= 2)
		{
			uint32_t parentCluster = targetLocation.isRoot ? 0 : targetLocation.firstCluster;
			uint64_t clusterStart = ClusterOffset (firstCluster);

			std::vector <uint8_t> dotDot (kSlotSize);
			ReadDevice (clusterStart + kSlotSize, dotDot.data (), dotDot.size ());

			WriteLe16 (dotDot.data () + 20, (uint16_t) ((parentCluster >> 16) & 0xFFFF));
			WriteLe16 (dotDot.data () + 26, (uint16_t) (parentCluster & 0xFFFF));

			WriteDevice (clusterStart + kSlotSize, dotDot.data (), dotDot.size ());
		}
	}

	void FatFs::Truncate (const std::string &path, uint64_t size)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::string parent = ParentPath (path);
		std::string name = BaseName (path);

		DirLocation location = ResolveDirectory (parent);
		std::vector <RawSlot> slots = ReadSlots (location);
		FoundEntry entry = FindInSlots (slots, name);

		if ((entry.shortEntry[11] & kAttrDirectory) != 0)
			throw Error ("cannot truncate a directory");

		uint64_t currentSize = ReadLe32 (entry.shortEntry.data () + 28);
		uint32_t firstCluster = ((uint32_t) ReadLe16 (entry.shortEntry.data () + 20) << 16)
			| ReadLe16 (entry.shortEntry.data () + 26);

		uint64_t clustersNeeded = (size + info_.clusterSize - 1) / info_.clusterSize;
		std::vector <uint32_t> chain = ReadChain (firstCluster);

		if (clustersNeeded < chain.size ())
		{
			for (size_t i = (size_t) clustersNeeded; i < chain.size (); i++)
				FatSet (chain[i], 0);

			if (clustersNeeded == 0)
			{
				firstCluster = 0;
			}
			else
			{
				uint32_t lastKept = chain[(size_t) clustersNeeded - 1];
				uint32_t endOfChain = info_.type == FatType::Fat12 ? 0xFFF
					: (info_.type == FatType::Fat16 ? 0xFFFF : 0x0FFFFFFF);

				FatSet (lastKept, endOfChain);

				// Clear the tail of the last retained cluster.
				uint64_t tailOffset = size % info_.clusterSize;

				if (tailOffset != 0)
				{
					uint64_t clusterStart = ClusterOffset (lastKept);
					std::vector <uint8_t> zeros ((size_t) (info_.clusterSize - tailOffset), 0);
					WriteDevice (clusterStart + tailOffset, zeros.data (), zeros.size ());
				}
			}
		}
		else if (clustersNeeded > chain.size ())
		{
			uint32_t previous = chain.empty () ? 0 : chain[chain.size () - 1];

			for (size_t i = chain.size (); i < (size_t) clustersNeeded; i++)
			{
				uint32_t cluster = AllocateCluster (previous);

				if (firstCluster == 0)
					firstCluster = cluster;

				previous = cluster;
			}
		}

		std::vector <uint8_t> shortEntry = entry.shortEntry;
		WriteLe16 (shortEntry.data () + 20, (uint16_t) ((firstCluster >> 16) & 0xFFFF));
		WriteLe16 (shortEntry.data () + 26, (uint16_t) (firstCluster & 0xFFFF));
		WriteLe32 (shortEntry.data () + 28, (uint32_t) size);

		uint16_t date = 0;
		uint16_t time = 0;
		UnixToFatTime (Now (), date, time);
		WriteLe16 (shortEntry.data () + 22, time);
		WriteLe16 (shortEntry.data () + 24, date);

		UpdateEntry (location, name, shortEntry);

		(void) currentSize;
	}

	uint64_t FatFs::FileSize (const std::string &path)
	{
		return Stat (path).size;
	}

	size_t FatFs::ReadFile (const std::string &path, uint64_t offset, uint8_t *buffer, size_t length)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::string parent = ParentPath (path);
		std::string name = BaseName (path);

		DirLocation location = ResolveDirectory (parent);
		std::vector <RawSlot> slots = ReadSlots (location);
		FoundEntry entry = FindInSlots (slots, name);

		if ((entry.shortEntry[11] & kAttrDirectory) != 0)
			throw Error ("cannot read a directory");

		uint64_t fileSize = ReadLe32 (entry.shortEntry.data () + 28);

		if (offset >= fileSize)
			return 0;

		if (offset + length > fileSize)
			length = (size_t) (fileSize - offset);

		uint32_t firstCluster = ((uint32_t) ReadLe16 (entry.shortEntry.data () + 20) << 16)
			| ReadLe16 (entry.shortEntry.data () + 26);

		std::vector <uint32_t> chain = ReadChain (firstCluster);

		uint64_t clusterIndex = offset / info_.clusterSize;
		uint64_t offsetInCluster = offset % info_.clusterSize;

		if (clusterIndex >= chain.size ())
			throw Error ("corrupted file: cluster chain is too short");

		size_t done = 0;

		while (done < length)
		{
			uint64_t clusterStart = ClusterOffset (chain[(size_t) clusterIndex]);
			size_t chunk = (size_t) (info_.clusterSize - offsetInCluster);

			if (chunk > length - done)
				chunk = length - done;

			ReadDevice (clusterStart + offsetInCluster, buffer + done, chunk);

			done += chunk;
			offsetInCluster = 0;
			clusterIndex++;

			if (clusterIndex >= chain.size () && done < length)
				throw Error ("corrupted file: cluster chain ended unexpectedly");
		}

		return done;
	}

	void FatFs::WriteFile (const std::string &path, uint64_t offset, const uint8_t *buffer, size_t length)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::string parent = ParentPath (path);
		std::string name = BaseName (path);

		if (!Exists (path))
			CreateFile (path);

		DirLocation location = ResolveDirectory (parent);
		std::vector <RawSlot> slots = ReadSlots (location);
		FoundEntry entry = FindInSlots (slots, name);

		if ((entry.shortEntry[11] & kAttrDirectory) != 0)
			throw Error ("cannot write to a directory");

		uint64_t fileSize = ReadLe32 (entry.shortEntry.data () + 28);
		uint32_t firstCluster = ((uint32_t) ReadLe16 (entry.shortEntry.data () + 20) << 16)
			| ReadLe16 (entry.shortEntry.data () + 26);

		if (length == 0)
			return;

		uint64_t end = offset + length;
		uint64_t clustersNeeded = (end + info_.clusterSize - 1) / info_.clusterSize;

		std::vector <uint32_t> chain = ReadChain (firstCluster);

		while (chain.size () < clustersNeeded)
		{
			uint32_t previous = chain.empty () ? 0 : chain[chain.size () - 1];
			uint32_t cluster = AllocateCluster (previous);

			if (firstCluster == 0)
				firstCluster = cluster;

			chain.push_back (cluster);
		}

		uint64_t clusterIndex = offset / info_.clusterSize;
		uint64_t offsetInCluster = offset % info_.clusterSize;
		size_t done = 0;

		while (done < length)
		{
			uint64_t clusterStart = ClusterOffset (chain[(size_t) clusterIndex]);
			size_t chunk = (size_t) (info_.clusterSize - offsetInCluster);

			if (chunk > length - done)
				chunk = length - done;

			WriteDevice (clusterStart + offsetInCluster, buffer + done, chunk);

			done += chunk;
			offsetInCluster = 0;
			clusterIndex++;
		}

		std::vector <uint8_t> shortEntry = entry.shortEntry;
		WriteLe16 (shortEntry.data () + 20, (uint16_t) ((firstCluster >> 16) & 0xFFFF));
		WriteLe16 (shortEntry.data () + 26, (uint16_t) (firstCluster & 0xFFFF));

		if (end > fileSize)
			WriteLe32 (shortEntry.data () + 28, (uint32_t) end);

		uint16_t date = 0;
		uint16_t time = 0;
		UnixToFatTime (Now (), date, time);
		WriteLe16 (shortEntry.data () + 22, time);
		WriteLe16 (shortEntry.data () + 24, date);
		WriteLe16 (shortEntry.data () + 18, date);

		UpdateEntry (location, name, shortEntry);
	}

	uint64_t FatFs::FreeBytes ()
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		uint64_t freeClusters = 0;
		uint64_t cachedSector = (uint64_t) -1;
		std::vector <uint8_t> sector;

		uint32_t maxCluster = (uint32_t) (info_.totalClusters + 2);

		for (uint32_t cluster = 2; cluster < maxCluster; cluster++)
		{
			uint64_t offset;
			uint32_t width;

			switch (info_.type)
			{
			case FatType::Fat12:
				offset = (uint64_t) cluster + cluster / 2;
				width = 2;
				break;
			case FatType::Fat16:
				offset = (uint64_t) cluster * 2;
				width = 2;
				break;
			default:
				offset = (uint64_t) cluster * 4;
				width = 4;
				break;
			}

			uint64_t sectorIndex = offset / info_.bytesPerSector;
			size_t offsetInSector = (size_t) (offset % info_.bytesPerSector);

			uint8_t raw[4];

			if (offsetInSector + width <= info_.bytesPerSector)
			{
				if (sectorIndex != cachedSector)
				{
					sector = LoadFatSector (sectorIndex);
					cachedSector = sectorIndex;
				}

				memcpy (raw, sector.data () + offsetInSector, width);
			}
			else
			{
				FatRead (offset, raw, width);
			}

			uint32_t value;

			if (info_.type == FatType::Fat12)
			{
				uint16_t pair = ReadLe16 (raw);
				value = (cluster & 1) ? (uint32_t) (pair >> 4) : (uint32_t) (pair & 0x0FFF);
			}
			else if (info_.type == FatType::Fat16)
			{
				value = ReadLe16 (raw);
			}
			else
			{
				value = ReadLe32 (raw) & 0x0FFFFFFF;
			}

			if (IsFreeCluster (value))
				freeClusters++;
		}

		return freeClusters * info_.clusterSize;
	}

	void FatFs::Flush ()
	{
		if (!mounted_)
			return;

		FlushFat ();

		if (info_.type == FatType::Fat32 && fsInfoSector_ != 0)
		{
			uint8_t buffer[512];
			ReadDevice ((uint64_t) fsInfoSector_ * info_.bytesPerSector, buffer, sizeof (buffer));

			if (ReadLe32 (buffer) == 0x41615252 && ReadLe32 (buffer + 484) == 0x61417272)
			{
				uint64_t freeBytes = FreeBytes ();
				uint64_t freeClusters = info_.clusterSize != 0 ? freeBytes / info_.clusterSize : 0;

				WriteLe32 (buffer + 488, (uint32_t) freeClusters);
				WriteLe32 (buffer + 492, nextFreeCluster_ < 2 ? 2 : nextFreeCluster_);

				WriteDevice ((uint64_t) fsInfoSector_ * info_.bytesPerSector, buffer, sizeof (buffer));
			}
		}
	}

	// --- text and time conversions -------------------------------------------

	std::string FatFs::Utf16ToUtf8 (const std::vector <uint16_t> &chars)
	{
		std::string result;

		for (size_t i = 0; i < chars.size (); i++)
		{
			uint32_t code = chars[i];

			if (code >= 0xD800 && code <= 0xDBFF && i + 1 < chars.size ())
			{
				uint32_t low = chars[i + 1];

				if (low >= 0xDC00 && low <= 0xDFFF)
				{
					code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
					i++;
				}
			}

			if (code < 0x80)
			{
				result.push_back ((char) code);
			}
			else if (code < 0x800)
			{
				result.push_back ((char) (0xC0 | (code >> 6)));
				result.push_back ((char) (0x80 | (code & 0x3F)));
			}
			else if (code < 0x10000)
			{
				result.push_back ((char) (0xE0 | (code >> 12)));
				result.push_back ((char) (0x80 | ((code >> 6) & 0x3F)));
				result.push_back ((char) (0x80 | (code & 0x3F)));
			}
			else
			{
				result.push_back ((char) (0xF0 | (code >> 18)));
				result.push_back ((char) (0x80 | ((code >> 12) & 0x3F)));
				result.push_back ((char) (0x80 | ((code >> 6) & 0x3F)));
				result.push_back ((char) (0x80 | (code & 0x3F)));
			}
		}

		return result;
	}

	std::vector <uint16_t> FatFs::Utf8ToUtf16 (const std::string &text)
	{
		std::vector <uint16_t> result;

		size_t i = 0;

		while (i < text.size ())
		{
			unsigned char c = (unsigned char) text[i];
			uint32_t code;
			size_t extra;

			if (c < 0x80)
			{
				code = c;
				extra = 0;
			}
			else if ((c & 0xE0) == 0xC0)
			{
				code = c & 0x1F;
				extra = 1;
			}
			else if ((c & 0xF0) == 0xE0)
			{
				code = c & 0x0F;
				extra = 2;
			}
			else if ((c & 0xF8) == 0xF0)
			{
				code = c & 0x07;
				extra = 3;
			}
			else
			{
				code = 0xFFFD;
				extra = 0;
			}

			if (extra > 0 && i + extra >= text.size ())
			{
				code = 0xFFFD;
				extra = 0;
			}
			else
			{
				for (size_t k = 1; k <= extra; k++)
					code = (code << 6) | ((unsigned char) text[i + k] & 0x3F);
			}

			i += extra + 1;

			if (code >= 0x10000)
			{
				code -= 0x10000;
				result.push_back ((uint16_t) (0xD800 + (code >> 10)));
				result.push_back ((uint16_t) (0xDC00 + (code & 0x3FF)));
			}
			else
			{
				result.push_back ((uint16_t) code);
			}
		}

		return result;
	}

	uint64_t FatFs::FatTimeToUnix (uint16_t date, uint16_t time, uint8_t tenths)
	{
		if (date == 0)
			return 0;

		struct tm parts;
		memset (&parts, 0, sizeof (parts));

		parts.tm_year = ((date >> 9) & 0x7F) + 80;
		parts.tm_mon = ((date >> 5) & 0x0F) - 1;
		parts.tm_mday = date & 0x1F;
		parts.tm_hour = (time >> 11) & 0x1F;
		parts.tm_min = (time >> 5) & 0x3F;
		parts.tm_sec = (time & 0x1F) * 2;
		parts.tm_isdst = 0;

		time_t result = timegm (&parts);

		if (result == (time_t) -1)
			return 0;

		return (uint64_t) result + tenths / 100;
	}

	void FatFs::UnixToFatTime (uint64_t unixTime, uint16_t &date, uint16_t &time)
	{
		time_t raw = (time_t) unixTime;
		struct tm parts;

		gmtime_r (&raw, &parts);

		int year = parts.tm_year + 1900;

		if (year < 1980)
			year = 1980;

		if (year > 2107)
			year = 2107;

		date = (uint16_t) (((year - 1980) << 9) | ((parts.tm_mon + 1) << 5) | parts.tm_mday);
		time = (uint16_t) ((parts.tm_hour << 11) | (parts.tm_min << 5) | (parts.tm_sec / 2));
	}

	uint64_t FatFs::Now ()
	{
		return (uint64_t) time (NULL);
	}
}
