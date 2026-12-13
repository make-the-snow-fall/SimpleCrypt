#include "exfat_fs.h"

#include <algorithm>
#include <cstring>
#include <ctime>

namespace fat
{
	namespace
	{
		const size_t kSlotSize = 32;

		// Directory entry types.
		const uint8_t kEntryEnd = 0x00;
		const uint8_t kEntryAllocationBitmap = 0x81;
		const uint8_t kEntryUpcaseTable = 0x82;
		const uint8_t kEntryVolumeLabel = 0x83;
		const uint8_t kEntryFile = 0x85;
		const uint8_t kEntryStream = 0xC0;
		const uint8_t kEntryName = 0xC1;

		// File attributes.
		const uint16_t kAttrReadOnly = 0x01;
		const uint16_t kAttrHidden = 0x02;
		const uint16_t kAttrSystem = 0x04;
		const uint16_t kAttrDirectory = 0x10;
		const uint16_t kAttrArchive = 0x20;

		// Number of adjacent FAT sectors fetched in one device read. Walking a
		// cluster chain is sequential, so reading one sector per step would cost
		// one USB command per step.
		const uint64_t kFatBlockSectors = 64;
		const size_t kFatLruSectors = 512;

		// exFAT stores timestamps as a FAT style bit field, not as a 100 ns
		// count since 1601: seconds in bits 0-4 (two second resolution),
		// minutes 5-10, hours 11-15, day 16-20, month 21-24, year 25-31.
		uint64_t FatTimeToUnix (uint32_t fatTime)
		{
			uint32_t second = (fatTime & 0x1F) * 2;
			uint32_t minute = (fatTime >> 5) & 0x3F;
			uint32_t hour = (fatTime >> 11) & 0x1F;
			uint32_t day = (fatTime >> 16) & 0x1F;
			uint32_t month = (fatTime >> 21) & 0x0F;
			uint32_t year = (fatTime >> 25) & 0x7F;

			if (day == 0 || month == 0 || month > 12)
				return 0;

			struct tm parts = { };
			parts.tm_year = static_cast <int> (year) + 80;   // years since 1900
			parts.tm_mon = static_cast <int> (month) - 1;
			parts.tm_mday = static_cast <int> (day);
			parts.tm_hour = static_cast <int> (hour);
			parts.tm_min = static_cast <int> (minute);
			parts.tm_sec = static_cast <int> (second);

			time_t result = timegm (&parts);

			return result < 0 ? 0 : static_cast <uint64_t> (result);
		}

		uint16_t ReadLe16 (const uint8_t *data)
		{
			return static_cast <uint16_t> (data[0] | (data[1] << 8));
		}

		uint32_t ReadLe32 (const uint8_t *data)
		{
			return static_cast <uint32_t> (data[0])
				| (static_cast <uint32_t> (data[1]) << 8)
				| (static_cast <uint32_t> (data[2]) << 16)
				| (static_cast <uint32_t> (data[3]) << 24);
		}

		uint64_t ReadLe64 (const uint8_t *data)
		{
			return static_cast <uint64_t> (ReadLe32 (data))
				| (static_cast <uint64_t> (ReadLe32 (data + 4)) << 32);
		}

		bool IsPowerOfTwo (uint64_t value)
		{
			return value != 0 && (value & (value - 1)) == 0;
		}

		void WriteLe16 (uint8_t *data, uint16_t value)
		{
			data[0] = static_cast <uint8_t> (value & 0xFF);
			data[1] = static_cast <uint8_t> ((value >> 8) & 0xFF);
		}

		void WriteLe32 (uint8_t *data, uint32_t value)
		{
			data[0] = static_cast <uint8_t> (value & 0xFF);
			data[1] = static_cast <uint8_t> ((value >> 8) & 0xFF);
			data[2] = static_cast <uint8_t> ((value >> 16) & 0xFF);
			data[3] = static_cast <uint8_t> ((value >> 24) & 0xFF);
		}

		void WriteLe64 (uint8_t *data, uint64_t value)
		{
			WriteLe32 (data, static_cast <uint32_t> (value & 0xFFFFFFFFu));
			WriteLe32 (data + 4, static_cast <uint32_t> (value >> 32));
		}
	}

	ExFatFs::ExFatFs (const std::shared_ptr <BlockDevice> &device)
		: device_ (device),
		mounted_ (false),
		fatOffset_ (0),
		fatLength_ (0),
		clusterHeapOffset_ (0),
		clusterCount_ (0),
		rootCluster_ (0),
		fatMaxCachedSectors_ (kFatLruSectors),
		bitmapCluster_ (0),
		bitmapLength_ (0),
		bitmapDirty_ (false)
	{
	}

	ExFatFs::~ExFatFs ()
	{
	}

	void ExFatFs::ReadDevice (uint64_t offset, void *buffer, size_t length)
	{
		if (offset + length > device_->Size ())
			throw Error ("read beyond the end of the volume data area");

		device_->Read (offset, buffer, length);
	}

	void ExFatFs::WriteDevice (uint64_t offset, const void *buffer, size_t length)
	{
		if (offset + length > device_->Size ())
			throw Error ("write beyond the end of the volume data area");

		device_->Write (offset, buffer, length);
	}

	uint64_t ExFatFs::ClusterOffset (uint32_t cluster) const
	{
		if (cluster < 2 || cluster >= clusterCount_ + 2)
			throw Error ("cluster number out of range");

		uint64_t sector = clusterHeapOffset_
			+ static_cast <uint64_t> (cluster - 2) * info_.sectorsPerCluster;

		return sector * info_.bytesPerSector;
	}

	void ExFatFs::Mount ()
	{
		if (mounted_)
			return;

		if (device_->Size () < 512)
			throw Error ("the volume data area is too small to hold a filesystem");

		uint8_t boot[512];
		ReadDevice (0, boot, sizeof (boot));

		// The OEM name identifies exFAT; the boot signature alone is shared with
		// FAT and NTFS, so it cannot be used to tell them apart.
		if (memcmp (boot + 3, "EXFAT   ", 8) != 0)
			throw Error ("the volume does not contain an exFAT filesystem");

		if (boot[510] != 0x55 || boot[511] != 0xAA)
			throw Error ("bad exFAT boot sector signature");

		for (size_t i = 11; i < 64; i++)
		{
			if (boot[i] != 0)
				throw Error ("exFAT boot sector reserved area is not zero");
		}

		uint8_t bytesPerSectorShift = boot[108];
		uint8_t sectorsPerClusterShift = boot[109];
		uint8_t numberOfFats = boot[110];

		if (bytesPerSectorShift < 9 || bytesPerSectorShift > 12)
			throw Error ("unsupported exFAT sector size");

		if (bytesPerSectorShift + sectorsPerClusterShift > 25)
			throw Error ("unsupported exFAT cluster size");

		if (numberOfFats < 1 || numberOfFats > 2)
			throw Error ("unsupported exFAT FAT count");

		uint64_t volumeLength = ReadLe64 (boot + 72);

		fatOffset_ = ReadLe32 (boot + 80);
		fatLength_ = ReadLe32 (boot + 84);
		clusterHeapOffset_ = ReadLe32 (boot + 88);
		clusterCount_ = ReadLe32 (boot + 92);
		rootCluster_ = ReadLe32 (boot + 96);

		if (fatOffset_ == 0 || fatLength_ == 0 || clusterHeapOffset_ == 0)
			throw Error ("invalid exFAT layout");

		if (rootCluster_ < 2 || rootCluster_ >= clusterCount_ + 2)
			throw Error ("invalid exFAT root directory cluster");

		info_.type = FatType::ExFat;
		info_.typeName = "exFAT";
		info_.volumeLabel.clear ();
		info_.bytesPerSector = 1u << bytesPerSectorShift;
		info_.sectorsPerCluster = 1u << sectorsPerClusterShift;
		info_.clusterSize = info_.bytesPerSector * info_.sectorsPerCluster;
		info_.reservedSectors = static_cast <uint32_t> (fatOffset_);
		info_.fatCount = numberOfFats;
		info_.fatSizeBytes = fatLength_ * info_.bytesPerSector;
		info_.rootEntryCount = 0;
		info_.totalSectors = volumeLength;
		info_.totalClusters = clusterCount_;
		info_.dataStartSector = clusterHeapOffset_;
		info_.rootCluster = rootCluster_;
		info_.totalBytes = static_cast <uint64_t> (clusterCount_) * info_.clusterSize;

		// The volume label lives in the root directory, not in the boot sector.
		// Its DataLength is not known here, so the FAT is consulted for it.
		DirLocation root;
		root.firstCluster = rootCluster_;
		root.noFatChain = false;
		root.dataLength = 0;

		std::vector <uint8_t> rootBytes = ReadDirectoryBytes (root);

		for (size_t offset = 0; offset + kSlotSize <= rootBytes.size (); offset += kSlotSize)
		{
			const uint8_t *slot = rootBytes.data () + offset;

			if (slot[0] == kEntryEnd)
				break;

			if (slot[0] == kEntryVolumeLabel)
			{
				uint8_t nameLength = slot[1];
				info_.volumeLabel = Utf16ToUtf8 (slot + 2, std::min <size_t> (nameLength, 11));
				break;
			}
		}

		mounted_ = true;

		LoadAllocationBitmap ();
		LoadUpcaseTable ();
	}

	// --- FAT table -------------------------------------------------------------

	std::vector <uint8_t> ExFatFs::LoadFatSector (uint64_t sectorIndex)
	{
		if (sectorIndex >= fatLength_)
			throw Error ("exFAT FAT sector index out of range");

		std::map <uint64_t, std::vector <uint8_t> >::iterator it = fatCache_.find (sectorIndex);
		if (it != fatCache_.end ())
		{
			std::deque <uint64_t>::iterator pos =
				std::find (fatLru_.begin (), fatLru_.end (), sectorIndex);
			if (pos != fatLru_.end ())
				fatLru_.erase (pos);

			fatLru_.push_back (sectorIndex);
			return it->second;
		}

		uint64_t blockStart = (sectorIndex / kFatBlockSectors) * kFatBlockSectors;
		uint64_t blockCount = std::min (kFatBlockSectors, fatLength_ - blockStart);

		while (fatCache_.size () + blockCount > fatMaxCachedSectors_ && !fatLru_.empty ())
		{
			uint64_t victim = fatLru_.front ();
			fatLru_.pop_front ();
			fatCache_.erase (victim);
		}

		std::vector <uint8_t> block (
			static_cast <size_t> (blockCount * info_.bytesPerSector));

		ReadDevice ((fatOffset_ + blockStart) * info_.bytesPerSector,
			block.data (), block.size ());

		for (uint64_t i = 0; i < blockCount; i++)
		{
			uint64_t index = blockStart + i;

			fatCache_[index] = std::vector <uint8_t> (
				block.begin () + static_cast <size_t> (i * info_.bytesPerSector),
				block.begin () + static_cast <size_t> ((i + 1) * info_.bytesPerSector));

			fatLru_.push_back (index);
		}

		return fatCache_[sectorIndex];
	}

	uint32_t ExFatFs::FatGet (uint32_t cluster)
	{
		uint64_t fatIndex = static_cast <uint64_t> (cluster) * 4;
		uint64_t sectorIndex = fatIndex / info_.bytesPerSector;
		uint32_t offsetInSector = static_cast <uint32_t> (fatIndex % info_.bytesPerSector);

		std::vector <uint8_t> sector = LoadFatSector (sectorIndex);

		if (offsetInSector + 4 > sector.size ())
			throw Error ("exFAT FAT entry crosses a sector boundary");

		return ReadLe32 (sector.data () + offsetInSector);
	}

	bool ExFatFs::IsEndOfChain (uint32_t value) const
	{
		return value >= 0xFFFFFFF8u;
	}

	void ExFatFs::StoreFatSector (uint64_t sectorIndex, const std::vector <uint8_t> &data)
	{
		fatCache_[sectorIndex] = data;
		fatDirty_.insert (sectorIndex);

		std::deque <uint64_t>::iterator pos =
			std::find (fatLru_.begin (), fatLru_.end (), sectorIndex);
		if (pos != fatLru_.end ())
			fatLru_.erase (pos);

		fatLru_.push_back (sectorIndex);
	}

	void ExFatFs::FatSet (uint32_t cluster, uint32_t value)
	{
		uint64_t fatIndex = static_cast <uint64_t> (cluster) * 4;
		uint64_t sectorIndex = fatIndex / info_.bytesPerSector;
		uint32_t offsetInSector = static_cast <uint32_t> (fatIndex % info_.bytesPerSector);

		std::vector <uint8_t> sector = LoadFatSector (sectorIndex);

		if (offsetInSector + 4 > sector.size ())
			throw Error ("exFAT FAT entry crosses a sector boundary");

		WriteLe32 (sector.data () + offsetInSector, value);
		StoreFatSector (sectorIndex, sector);
	}

	void ExFatFs::FlushFat ()
	{
		for (std::set <uint64_t>::iterator dirty = fatDirty_.begin ();
			dirty != fatDirty_.end (); ++dirty)
		{
			std::map <uint64_t, std::vector <uint8_t> >::iterator cached =
				fatCache_.find (*dirty);

			if (cached == fatCache_.end ())
				continue;

			// Every FAT copy has to be updated, not only the first one.
			for (uint32_t copy = 0; copy < info_.fatCount; copy++)
			{
				uint64_t target = fatOffset_
					+ static_cast <uint64_t> (copy) * fatLength_ + *dirty;

				WriteDevice (target * info_.bytesPerSector,
					cached->second.data (), cached->second.size ());
			}
		}

		fatDirty_.clear ();
	}

	// --- allocation bitmap -----------------------------------------------------

	void ExFatFs::LoadAllocationBitmap ()
	{
		bitmap_.clear ();
		bitmapCluster_ = 0;
		bitmapLength_ = 0;
		bitmapDirty_ = false;

		DirLocation root;
		root.firstCluster = rootCluster_;
		root.noFatChain = false;
		root.dataLength = 0;

		std::vector <uint8_t> rootBytes = ReadDirectoryBytes (root);

		for (size_t offset = 0; offset + kSlotSize <= rootBytes.size (); offset += kSlotSize)
		{
			const uint8_t *slot = rootBytes.data () + offset;

			if (slot[0] == kEntryEnd)
				break;

			if (slot[0] != kEntryAllocationBitmap)
				continue;

			bitmapCluster_ = ReadLe32 (slot + 20);
			bitmapLength_ = ReadLe64 (slot + 24);

			if (bitmapCluster_ < 2 || bitmapLength_ == 0)
				break;

			// The bitmap is allocated contiguously, so its clusters follow each
			// other without a FAT chain.
			std::vector <uint32_t> chain = ReadChain (bitmapCluster_, clusterCount_ + 2,
				true, bitmapLength_);

			bitmap_.resize (static_cast <size_t> (bitmapLength_));

			size_t copied = 0;

			for (size_t i = 0; i < chain.size () && copied < bitmap_.size (); i++)
			{
				size_t chunk = std::min (bitmap_.size () - copied,
					static_cast <size_t> (info_.clusterSize));

				ReadDevice (ClusterOffset (chain[i]), bitmap_.data () + copied, chunk);
				copied += chunk;
			}

			break;
		}
	}

	bool ExFatFs::BitmapGet (uint32_t cluster) const
	{
		// Without a bitmap nothing can be proven free, so every cluster is
		// treated as taken and allocation simply fails.
		if (cluster < 2 || bitmap_.empty ())
			return true;

		size_t byteIndex = cluster / 8;

		if (byteIndex >= bitmap_.size ())
			return true;

		return (bitmap_[byteIndex] & (1 << (cluster % 8))) != 0;
	}

	void ExFatFs::BitmapSet (uint32_t cluster, bool allocated)
	{
		if (cluster < 2 || bitmap_.empty ())
			return;

		size_t byteIndex = cluster / 8;

		if (byteIndex >= bitmap_.size ())
			return;

		if (allocated)
			bitmap_[byteIndex] |= static_cast <uint8_t> (1 << (cluster % 8));
		else
			bitmap_[byteIndex] &= static_cast <uint8_t> (~(1 << (cluster % 8)));

		bitmapDirty_ = true;
	}

	void ExFatFs::FlushBitmap ()
	{
		if (!bitmapDirty_ || bitmap_.empty ())
			return;

		std::vector <uint32_t> chain = ReadChain (bitmapCluster_, clusterCount_ + 2,
			true, bitmapLength_);

		size_t copied = 0;

		for (size_t i = 0; i < chain.size () && copied < bitmap_.size (); i++)
		{
			size_t chunk = std::min (bitmap_.size () - copied,
				static_cast <size_t> (info_.clusterSize));

			WriteDevice (ClusterOffset (chain[i]), bitmap_.data () + copied, chunk);
			copied += chunk;
		}

		bitmapDirty_ = false;
	}

	// --- cluster allocation ----------------------------------------------------

	uint32_t ExFatFs::AllocateCluster ()
	{
		for (uint32_t cluster = 2; cluster < clusterCount_ + 2; cluster++)
		{
			if (BitmapGet (cluster))
				continue;

			BitmapSet (cluster, true);
			FatSet (cluster, 0xFFFFFFFFu);
			ZeroCluster (cluster);

			return cluster;
		}

		throw Error ("the exFAT volume has no free clusters left");
	}

	void ExFatFs::ZeroCluster (uint32_t cluster)
	{
		std::vector <uint8_t> zeros (info_.clusterSize, 0);

		WriteDevice (ClusterOffset (cluster), zeros.data (), zeros.size ());
	}

	void ExFatFs::FreeChain (uint32_t firstCluster, bool noFatChain, uint64_t dataLength)
	{
		if (firstCluster < 2)
			return;

		std::vector <uint32_t> chain = ReadChain (firstCluster, clusterCount_ + 2,
			noFatChain, dataLength);

		for (size_t i = 0; i < chain.size (); i++)
		{
			FatSet (chain[i], 0);
			BitmapSet (chain[i], false);
		}
	}

	std::vector <uint32_t> ExFatFs::ReadChain (uint32_t firstCluster, uint64_t maxClusters,
		bool noFatChain, uint64_t dataLength)
	{
		std::vector <uint32_t> chain;

		if (firstCluster < 2 || firstCluster >= clusterCount_ + 2)
			return chain;

		if (noFatChain && dataLength > 0)
		{
			// A contiguous allocation has no FAT entry at all - the FAT slot for
			// such a file holds whatever the volume happened to contain, which is
			// what made every file look like a single cluster. The cluster count
			// follows from the data length instead.
			uint64_t needed = (dataLength + info_.clusterSize - 1) / info_.clusterSize;

			if (needed > maxClusters)
				needed = maxClusters;

			for (uint64_t i = 0; i < needed; i++)
			{
				uint32_t cluster = firstCluster + static_cast <uint32_t> (i);

				if (cluster >= clusterCount_ + 2)
					break;

				chain.push_back (cluster);
			}

			return chain;
		}

		uint32_t cluster = firstCluster;
		uint64_t guard = 0;

		while (cluster >= 2 && cluster < clusterCount_ + 2 && guard < maxClusters)
		{
			chain.push_back (cluster);

			uint32_t next = FatGet (cluster);

			if (IsEndOfChain (next))
				break;

			if (next == cluster)
				throw Error ("exFAT cluster chain points at itself");

			cluster = next;
			guard++;
		}

		if (guard >= maxClusters)
			throw Error ("exFAT cluster chain is longer than the volume allows");

		return chain;
	}

	// --- directories -----------------------------------------------------------

	std::vector <uint8_t> ExFatFs::ReadDirectoryBytes (const DirLocation &dir)
	{
		std::vector <uint32_t> chain = ReadChain (dir.firstCluster, clusterCount_ + 2,
			dir.noFatChain, dir.dataLength);

		std::vector <uint8_t> bytes (chain.size () * info_.clusterSize);

		for (size_t i = 0; i < chain.size (); i++)
		{
			ReadDevice (ClusterOffset (chain[i]),
				bytes.data () + i * info_.clusterSize, info_.clusterSize);
		}

		return bytes;
	}

	std::vector <ExFatFs::ParsedEntry> ExFatFs::ReadDirectory (const DirLocation &dir)
	{
		std::vector <ParsedEntry> entries;
		std::vector <uint8_t> bytes = ReadDirectoryBytes (dir);

		for (size_t offset = 0; offset + kSlotSize <= bytes.size (); offset += kSlotSize)
		{
			const uint8_t *slot = bytes.data () + offset;

			if (slot[0] == kEntryEnd)
				break;

			if (slot[0] != kEntryFile)
				continue;

			uint8_t secondaryCount = slot[1];

			if (offset + kSlotSize * (1 + static_cast <size_t> (secondaryCount)) > bytes.size ())
				break;

			ParsedEntry entry;
			// SetChecksum occupies offset 2-3, so FileAttributes starts at 4.
			entry.attributes = ReadLe16 (slot + 4);
			// The three timestamps are 4 bytes each, followed by the 10 ms
			// increments and UTC offsets at offset 20.
			entry.createdTime = FatTimeToUnix (ReadLe32 (slot + 8));
			entry.modifiedTime = FatTimeToUnix (ReadLe32 (slot + 12));
			entry.accessedTime = FatTimeToUnix (ReadLe32 (slot + 16));
			entry.firstCluster = 0;
			entry.dataLength = 0;
			entry.validDataLength = 0;
			entry.noFatChain = false;

			// The first secondary entry is the stream extension; the ones after it
			// carry the name in UTF-16, 15 code units each.
			const uint8_t *stream = slot + kSlotSize;
			bool haveStream = false;
			std::vector <uint16_t> nameUnits;

			for (uint8_t i = 0; i < secondaryCount; i++)
			{
				const uint8_t *secondary = slot + kSlotSize * (1 + static_cast <size_t> (i));

				if (secondary[0] == kEntryStream && !haveStream)
				{
					uint8_t nameLength = secondary[3];

					// Bit 1 of GeneralSecondaryFlags is NoFatChain: the allocation is
					// contiguous and has no entry in the FAT.
					entry.noFatChain = (secondary[1] & 0x02) != 0;

					entry.validDataLength = ReadLe64 (secondary + 8);
					entry.firstCluster = ReadLe32 (secondary + 20);
					entry.dataLength = ReadLe64 (secondary + 24);

					// Guard against a name length that disagrees with the number of
					// name entries actually present.
					size_t capacity = static_cast <size_t> (secondaryCount - 1) * 15;
					if (nameLength > capacity)
						nameLength = static_cast <uint8_t> (capacity);

					nameUnits.reserve (nameLength);
					haveStream = true;
				}
				else if (secondary[0] == kEntryName && haveStream)
				{
					for (size_t unit = 0; unit < 15; unit++)
					{
						uint16_t value = ReadLe16 (secondary + 2 + unit * 2);

						if (value == 0)
							break;

						nameUnits.push_back (value);
					}
				}
			}

			if (!haveStream)
				continue;

			// Drop a trailing NUL if the name entries were padded.
			while (!nameUnits.empty () && nameUnits.back () == 0)
				nameUnits.pop_back ();

			std::vector <uint8_t> utf16;
			utf16.reserve (nameUnits.size () * 2);

			for (uint16_t unit : nameUnits)
			{
				utf16.push_back (static_cast <uint8_t> (unit & 0xFF));
				utf16.push_back (static_cast <uint8_t> (unit >> 8));
			}

			entry.name = Utf16ToUtf8 (utf16.data (), nameUnits.size ());

			if (entry.name.empty ())
				continue;

			entries.push_back (entry);

			// Skip the secondary entries that were consumed with this file.
			offset += kSlotSize * static_cast <size_t> (secondaryCount);
		}

		return entries;
	}

	std::vector <std::string> ExFatFs::SplitPath (const std::string &path)
	{
		std::vector <std::string> parts;
		std::string current;

		for (char c : path)
		{
			if (c == '/')
			{
				if (!current.empty ())
					parts.push_back (current);

				current.clear ();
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

	std::string ExFatFs::JoinPath (const std::string &dir, const std::string &name)
	{
		if (dir.empty () || dir == "/")
			return "/" + name;

		return dir + "/" + name;
	}

	ExFatFs::DirLocation ExFatFs::ResolveDirectory (const std::string &path)
	{
		std::vector <std::string> parts = SplitPath (path);

		DirLocation location;
		location.firstCluster = rootCluster_;
		location.noFatChain = false;
		location.dataLength = 0;

		for (const std::string &part : parts)
		{
			std::vector <ParsedEntry> entries = ReadDirectory (location);
			bool found = false;

			for (const ParsedEntry &entry : entries)
			{
				if (entry.name != part)
					continue;

				if ((entry.attributes & kAttrDirectory) == 0)
					throw Error ("not a directory: " + part);

				location.firstCluster = entry.firstCluster;
				location.noFatChain = entry.noFatChain;
				location.dataLength = entry.dataLength;
				found = true;
				break;
			}

			if (!found)
				throw Error ("directory not found: " + part);
		}

		return location;
	}

	ExFatFs::ParsedEntry ExFatFs::FindEntry (const std::string &path)
	{
		std::vector <std::string> parts = SplitPath (path);

		if (parts.empty ())
			throw Error ("the root directory has no entry");

		std::string name = parts.back ();
		parts.pop_back ();

		std::string dir = "/";
		for (const std::string &part : parts)
			dir = JoinPath (dir, part);

		DirLocation location = ResolveDirectory (dir);

		for (const ParsedEntry &entry : ReadDirectory (location))
		{
			if (entry.name == name)
				return entry;
		}

		throw Error ("entry not found: " + path);
	}

	// --- directory slots --------------------------------------------------------

	void ExFatFs::WriteDirectoryBytes (const DirLocation &dir,
		const std::vector <uint8_t> &bytes)
	{
		std::vector <uint32_t> chain = ReadChain (dir.firstCluster, clusterCount_ + 2,
			dir.noFatChain, dir.dataLength);

		size_t copied = 0;

		for (size_t i = 0; i < chain.size () && copied < bytes.size (); i++)
		{
			size_t chunk = std::min (bytes.size () - copied,
				static_cast <size_t> (info_.clusterSize));

			WriteDevice (ClusterOffset (chain[i]), bytes.data () + copied, chunk);
			copied += chunk;
		}
	}

	size_t ExFatFs::FindFreeRun (const std::vector <uint8_t> &bytes, size_t needed) const
	{
		size_t run = 0;

		for (size_t offset = 0; offset + kSlotSize <= bytes.size (); offset += kSlotSize)
		{
			// InUse is bit 7 of EntryType. A clear bit means the slot can be
			// overwritten, and so is everything after an end-of-directory marker.
			if ((bytes[offset] & 0x80) == 0)
			{
				run++;

				if (run == needed)
					return offset - (needed - 1) * kSlotSize;
			}
			else
			{
				run = 0;
			}
		}

		return static_cast <size_t> (-1);
	}

	void ExFatFs::ExtendDirectory (DirLocation &, std::vector <uint8_t> &)
	{
		// Growing a directory means converting a contiguous allocation into a FAT
		// chain and rewriting the entry in the parent directory. That is not
		// implemented, so a full directory simply refuses new entries.
		throw Error ("the directory is full and cannot be extended");
	}

	std::string ExFatFs::ParseEntrySetName (const uint8_t *slots, size_t entryCount)
	{
		if (entryCount < 2)
			return std::string ();

		const uint8_t *stream = slots + kSlotSize;

		if (stream[0] != kEntryStream)
			return std::string ();

		size_t nameLength = stream[3];
		std::vector <uint8_t> utf16;
		utf16.reserve (nameLength * 2);

		for (size_t i = 2; i < entryCount; i++)
		{
			const uint8_t *nameEntry = slots + i * kSlotSize;

			if (nameEntry[0] != kEntryName)
				continue;

			for (size_t unit = 0; unit < 15; unit++)
			{
				size_t index = (i - 2) * 15 + unit;

				if (index >= nameLength)
					break;

				utf16.push_back (nameEntry[2 + unit * 2]);
				utf16.push_back (nameEntry[2 + unit * 2 + 1]);
			}
		}

		return Utf16ToUtf8 (utf16.data (), utf16.size () / 2);
	}

	// --- entry set construction ------------------------------------------------

	void ExFatFs::LoadUpcaseTable ()
	{
		upcaseTable_.clear ();

		DirLocation root;
		root.firstCluster = rootCluster_;
		root.noFatChain = false;
		root.dataLength = 0;

		std::vector <uint8_t> rootBytes = ReadDirectoryBytes (root);

		for (size_t offset = 0; offset + kSlotSize <= rootBytes.size (); offset += kSlotSize)
		{
			const uint8_t *slot = rootBytes.data () + offset;

			if (slot[0] == kEntryEnd)
				break;

			if (slot[0] != kEntryUpcaseTable)
				continue;

			uint32_t firstCluster = ReadLe32 (slot + 20);
			uint64_t dataLength = ReadLe64 (slot + 24);

			if (firstCluster < 2 || dataLength == 0 || (dataLength % 2) != 0)
				break;

			std::vector <uint32_t> chain = ReadChain (firstCluster, clusterCount_ + 2,
				true, dataLength);

			std::vector <uint8_t> table (static_cast <size_t> (dataLength));

			size_t copied = 0;

			for (size_t i = 0; i < chain.size () && copied < table.size (); i++)
			{
				size_t chunk = std::min (table.size () - copied,
					static_cast <size_t> (info_.clusterSize));

				ReadDevice (ClusterOffset (chain[i]), table.data () + copied, chunk);
				copied += chunk;
			}

			upcaseTable_.resize (table.size () / 2);

			for (size_t i = 0; i < upcaseTable_.size (); i++)
				upcaseTable_[i] = ReadLe16 (table.data () + i * 2);

			return;
		}
	}

	uint16_t ExFatFs::UpcaseUnit (uint16_t unit) const
	{
		if (unit < upcaseTable_.size ())
			return upcaseTable_[unit];

		// Characters outside the table are passed through unchanged.
		return unit;
	}

	uint16_t ExFatFs::ComputeSetChecksum (const uint8_t *entries, size_t entryCount)
	{
		uint16_t numberOfBytes = static_cast <uint16_t> (entryCount * kSlotSize);
		uint16_t checksum = 0;

		for (uint16_t i = 0; i < numberOfBytes; i++)
		{
			// The checksum field itself is excluded from the calculation.
			if (i == 2 || i == 3)
				continue;

			checksum = static_cast <uint16_t> (
				((checksum & 1) ? 0x8000 : 0) + (checksum >> 1) + entries[i]);
		}

		return checksum;
	}

	uint16_t ExFatFs::ComputeNameHash (const std::vector <uint16_t> &nameUnits) const
	{
		// The hash is computed over the up-cased name, one byte at a time.
		uint16_t hash = 0;

		for (uint16_t unit : nameUnits)
		{
			uint16_t upcased = UpcaseUnit (unit);

			hash = static_cast <uint16_t> (
				((hash & 1) ? 0x8000 : 0) + (hash >> 1) + (upcased & 0xFF));

			hash = static_cast <uint16_t> (
				((hash & 1) ? 0x8000 : 0) + (hash >> 1) + (upcased >> 8));
		}

		return hash;
	}

	uint32_t ExFatFs::UnixToFatTime (uint64_t unixTime)
	{
		time_t raw = static_cast <time_t> (unixTime);
		struct tm parts;
		gmtime_r (&raw, &parts);

		uint32_t fatTime = 0;
		fatTime |= static_cast <uint32_t> (parts.tm_sec / 2) & 0x1F;
		fatTime |= (static_cast <uint32_t> (parts.tm_min) & 0x3F) << 5;
		fatTime |= (static_cast <uint32_t> (parts.tm_hour) & 0x1F) << 11;
		fatTime |= (static_cast <uint32_t> (parts.tm_mday) & 0x1F) << 16;
		fatTime |= (static_cast <uint32_t> (parts.tm_mon + 1) & 0x0F) << 21;
		fatTime |= (static_cast <uint32_t> (parts.tm_year - 80) & 0x7F) << 25;

		return fatTime;
	}

	std::vector <uint16_t> ExFatFs::Utf8ToUtf16 (const std::string &text)
	{
		std::vector <uint16_t> units;
		size_t i = 0;

		while (i < text.size ())
		{
			uint8_t byte = static_cast <uint8_t> (text[i]);
			uint32_t codePoint;

			if (byte < 0x80)
			{
				codePoint = byte;
				i += 1;
			}
			else if ((byte & 0xE0) == 0xC0 && i + 1 < text.size ())
			{
				codePoint = ((byte & 0x1Fu) << 6)
					| (static_cast <uint8_t> (text[i + 1]) & 0x3Fu);
				i += 2;
			}
			else if ((byte & 0xF0) == 0xE0 && i + 2 < text.size ())
			{
				codePoint = ((byte & 0x0Fu) << 12)
					| ((static_cast <uint8_t> (text[i + 1]) & 0x3Fu) << 6)
					| (static_cast <uint8_t> (text[i + 2]) & 0x3Fu);
				i += 3;
			}
			else if ((byte & 0xF8) == 0xF0 && i + 3 < text.size ())
			{
				codePoint = ((byte & 0x07u) << 18)
					| ((static_cast <uint8_t> (text[i + 1]) & 0x3Fu) << 12)
					| ((static_cast <uint8_t> (text[i + 2]) & 0x3Fu) << 6)
					| (static_cast <uint8_t> (text[i + 3]) & 0x3Fu);
				i += 4;
			}
			else
			{
				i += 1;
				continue;
			}

			if (codePoint < 0x10000)
			{
				units.push_back (static_cast <uint16_t> (codePoint));
			}
			else
			{
				codePoint -= 0x10000;
				units.push_back (static_cast <uint16_t> (0xD800 + (codePoint >> 10)));
				units.push_back (static_cast <uint16_t> (0xDC00 + (codePoint & 0x3FF)));
			}
		}

		return units;
	}

	std::vector <uint8_t> ExFatFs::BuildEntrySet (const std::string &name, uint16_t attributes,
		uint32_t firstCluster, uint64_t dataLength, bool noFatChain) const
	{
		std::vector <uint16_t> nameUnits = Utf8ToUtf16 (name);

		if (nameUnits.empty ())
			throw Error ("the entry name is empty");

		if (nameUnits.size () > 255)
			throw Error ("the entry name is too long");

		size_t nameEntryCount = (nameUnits.size () + 14) / 15;
		size_t entryCount = 2 + nameEntryCount;   // file + stream + name entries

		std::vector <uint8_t> bytes (entryCount * kSlotSize, 0);

		uint32_t now = UnixToFatTime (static_cast <uint64_t> (time (nullptr)));

		uint8_t *file = bytes.data ();
		file[0] = kEntryFile;
		file[1] = static_cast <uint8_t> (entryCount - 1);   // SecondaryCount
		WriteLe16 (file + 4, attributes);
		WriteLe32 (file + 8, now);
		WriteLe32 (file + 12, now);
		WriteLe32 (file + 16, now);

		uint8_t *stream = bytes.data () + kSlotSize;
		stream[0] = kEntryStream;
		// Bit 0 is AllocationPossible, bit 1 is NoFatChain.
		stream[1] = static_cast <uint8_t> (0x01 | (noFatChain ? 0x02 : 0x00));
		stream[3] = static_cast <uint8_t> (nameUnits.size ());
		WriteLe16 (stream + 4, ComputeNameHash (nameUnits));
		WriteLe64 (stream + 8, dataLength);    // ValidDataLength
		WriteLe32 (stream + 20, firstCluster);
		WriteLe64 (stream + 24, dataLength);   // DataLength

		for (size_t i = 0; i < nameEntryCount; i++)
		{
			uint8_t *nameEntry = bytes.data () + (2 + i) * kSlotSize;
			nameEntry[0] = kEntryName;

			for (size_t unit = 0; unit < 15; unit++)
			{
				size_t index = i * 15 + unit;

				if (index >= nameUnits.size ())
					break;

				WriteLe16 (nameEntry + 2 + unit * 2, nameUnits[index]);
			}
		}

		// The checksum covers the whole set, so it is written last.
		WriteLe16 (file + 2, ComputeSetChecksum (bytes.data (), entryCount));

		return bytes;
	}

	void ExFatFs::AddEntry (const DirLocation &dir, const std::string &name, uint16_t attributes,
		uint32_t firstCluster, uint64_t dataLength, bool noFatChain)
	{
		std::vector <uint8_t> bytes = ReadDirectoryBytes (dir);
		std::vector <uint8_t> entrySet = BuildEntrySet (name, attributes, firstCluster,
			dataLength, noFatChain);

		size_t needed = entrySet.size () / kSlotSize;
		size_t offset = FindFreeRun (bytes, needed);

		if (offset == static_cast <size_t> (-1))
			throw Error ("the directory has no room for another entry");

		std::copy (entrySet.begin (), entrySet.end (),
			bytes.begin () + static_cast <size_t> (offset));

		WriteDirectoryBytes (dir, bytes);
	}

	void ExFatFs::RemoveEntry (const DirLocation &dir, const std::string &name)
	{
		std::vector <uint8_t> bytes = ReadDirectoryBytes (dir);

		for (size_t offset = 0; offset + kSlotSize <= bytes.size (); offset += kSlotSize)
		{
			uint8_t *slot = bytes.data () + offset;

			if (slot[0] == kEntryEnd)
				break;

			if (slot[0] != kEntryFile)
				continue;

			size_t entryCount = 1 + static_cast <size_t> (slot[1]);

			if (offset + entryCount * kSlotSize > bytes.size ())
				break;

			if (ParseEntrySetName (slot, entryCount) == name)
			{
				// Clearing InUse frees the whole set; the bytes are left in place
				// so nothing has to be moved.
				for (size_t i = 0; i < entryCount; i++)
					bytes[offset + i * kSlotSize] &= 0x7F;

				WriteDirectoryBytes (dir, bytes);
				return;
			}

			offset += (entryCount - 1) * kSlotSize;
		}

		throw Error ("entry not found: " + name);
	}

	void ExFatFs::UpdateEntryAllocation (const DirLocation &dir, const std::string &name,
		uint32_t firstCluster, uint64_t dataLength, bool noFatChain)
	{
		std::vector <uint8_t> bytes = ReadDirectoryBytes (dir);

		for (size_t offset = 0; offset + kSlotSize <= bytes.size (); offset += kSlotSize)
		{
			uint8_t *slot = bytes.data () + offset;

			if (slot[0] == kEntryEnd)
				break;

			if (slot[0] != kEntryFile)
				continue;

			size_t entryCount = 1 + static_cast <size_t> (slot[1]);

			if (offset + entryCount * kSlotSize > bytes.size ())
				break;

			if (ParseEntrySetName (slot, entryCount) == name)
			{
				uint8_t *stream = slot + kSlotSize;

				stream[1] = static_cast <uint8_t> (
					(stream[1] & ~0x02) | (noFatChain ? 0x02 : 0x00));

				WriteLe64 (stream + 8, dataLength);    // ValidDataLength
				WriteLe32 (stream + 20, firstCluster);
				WriteLe64 (stream + 24, dataLength);   // DataLength

				// The set checksum covers every entry, so it has to be redone.
				WriteLe16 (slot + 2, ComputeSetChecksum (slot, entryCount));

				WriteDirectoryBytes (dir, bytes);
				return;
			}

			offset += (entryCount - 1) * kSlotSize;
		}

		throw Error ("entry not found: " + name);
	}

	// --- public interface ------------------------------------------------------

	std::vector <DirEntry> ExFatFs::ListDirectory (const std::string &path)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		DirLocation location = ResolveDirectory (path);

		std::vector <DirEntry> result;

		for (const ParsedEntry &entry : ReadDirectory (location))
			result.push_back (ToDirEntry (entry));

		return result;
	}

	bool ExFatFs::Exists (const std::string &path)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		try
		{
			FindEntry (path);
			return true;
		}
		catch (const Error &)
		{
			return false;
		}
	}

	DirEntry ExFatFs::Stat (const std::string &path)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		return ToDirEntry (FindEntry (path));
	}

	uint64_t ExFatFs::FileSize (const std::string &path)
	{
		return FindEntry (path).dataLength;
	}

	size_t ExFatFs::ReadFile (const std::string &path, uint64_t offset,
		uint8_t *buffer, size_t length)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		ParsedEntry entry = FindEntry (path);

		if ((entry.attributes & kAttrDirectory) != 0)
			throw Error ("cannot read a directory");

		if (offset >= entry.dataLength)
			return 0;

		size_t available = static_cast <size_t> (
			std::min <uint64_t> (length, entry.dataLength - offset));

		std::vector <uint32_t> chain = ReadChain (entry.firstCluster, clusterCount_ + 2,
			entry.noFatChain, entry.dataLength);

		size_t copied = 0;
		uint64_t position = offset;

		while (copied < available)
		{
			uint64_t clusterIndex = position / info_.clusterSize;
			uint64_t offsetInCluster = position % info_.clusterSize;

			if (clusterIndex >= chain.size ())
				break;

			size_t chunk = static_cast <size_t> (
				std::min <uint64_t> (available - copied, info_.clusterSize - offsetInCluster));

			ReadDevice (ClusterOffset (chain[static_cast <size_t> (clusterIndex)]) + offsetInCluster,
				buffer + copied, chunk);

			copied += chunk;
			position += chunk;
		}

		return copied;
	}

	uint64_t ExFatFs::FreeBytes ()
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		uint64_t freeClusters = 0;

		for (uint32_t cluster = 2; cluster < clusterCount_ + 2; cluster++)
		{
			if (!BitmapGet (cluster))
				freeClusters++;
		}

		return freeClusters * info_.clusterSize;
	}

	void ExFatFs::Flush ()
	{
		FlushFat ();
		FlushBitmap ();
	}

	void ExFatFs::WriteFile (const std::string &path, uint64_t offset,
		const uint8_t *buffer, size_t length)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		if (length == 0)
			return;

		ParsedEntry entry = FindEntry (path);

		if ((entry.attributes & kAttrDirectory) != 0)
			throw Error ("cannot write to a directory");

		if (offset + length > entry.dataLength)
		{
			// Truncate allocates the extra clusters and rewrites the entry, so the
			// file has to be read again afterwards.
			Truncate (path, offset + length);
			entry = FindEntry (path);
		}

		std::vector <uint32_t> chain = ReadChain (entry.firstCluster, clusterCount_ + 2,
			entry.noFatChain, entry.dataLength);

		size_t written = 0;
		uint64_t position = offset;

		while (written < length)
		{
			uint64_t clusterIndex = position / info_.clusterSize;
			uint64_t offsetInCluster = position % info_.clusterSize;

			if (clusterIndex >= chain.size ())
				throw Error ("the cluster chain is shorter than the file size");

			size_t chunk = static_cast <size_t> (
				std::min <uint64_t> (length - written,
					info_.clusterSize - offsetInCluster));

			WriteDevice (
				ClusterOffset (chain[static_cast <size_t> (clusterIndex)]) + offsetInCluster,
				buffer + written, chunk);

			written += chunk;
			position += chunk;
		}
	}

	// --- mutating operations ---------------------------------------------------

	void ExFatFs::CreateFile (const std::string &path)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::vector <std::string> parts = SplitPath (path);

		if (parts.empty ())
			throw Error ("the path has no file name");

		std::string name = parts.back ();
		parts.pop_back ();

		std::string dirPath = "/";
		for (const std::string &part : parts)
			dirPath = JoinPath (dirPath, part);

		DirLocation dir = ResolveDirectory (dirPath);

		for (const ParsedEntry &existing : ReadDirectory (dir))
		{
			if (existing.name == name)
				throw Error ("an entry with that name already exists");
		}

		// An empty file needs no clusters at all.
		AddEntry (dir, name, kAttrArchive, 0, 0, true);
	}

	void ExFatFs::CreateDirectory (const std::string &path)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		std::vector <std::string> parts = SplitPath (path);

		if (parts.empty ())
			throw Error ("the path has no directory name");

		std::string name = parts.back ();
		parts.pop_back ();

		std::string dirPath = "/";
		for (const std::string &part : parts)
			dirPath = JoinPath (dirPath, part);

		DirLocation dir = ResolveDirectory (dirPath);

		for (const ParsedEntry &existing : ReadDirectory (dir))
		{
			if (existing.name == name)
				throw Error ("an entry with that name already exists");
		}

		// A new directory gets one zeroed cluster, which already contains nothing
		// but end-of-directory markers. It is described by a FAT chain rather than
		// a contiguous run so that it can be extended later.
		uint32_t cluster = AllocateCluster ();

		AddEntry (dir, name, kAttrDirectory, cluster, 0, false);
	}

	void ExFatFs::Delete (const std::string &path, bool recursive)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		ParsedEntry entry = FindEntry (path);

		if ((entry.attributes & kAttrDirectory) != 0)
		{
			std::vector <ParsedEntry> children = ReadDirectory (ResolveDirectory (path));

			if (!children.empty () && !recursive)
				throw Error ("the directory is not empty");

			for (const ParsedEntry &child : children)
				Delete (JoinPath (path, child.name), true);
		}

		std::vector <std::string> parts = SplitPath (path);
		std::string name = parts.back ();
		parts.pop_back ();

		std::string dirPath = "/";
		for (const std::string &part : parts)
			dirPath = JoinPath (dirPath, part);

		FreeChain (entry.firstCluster, entry.noFatChain, entry.dataLength);
		RemoveEntry (ResolveDirectory (dirPath), name);
	}

	void ExFatFs::Rename (const std::string &from, const std::string &to)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		ParsedEntry entry = FindEntry (from);

		std::vector <std::string> toParts = SplitPath (to);

		if (toParts.empty ())
			throw Error ("the target path has no name");

		std::string toName = toParts.back ();
		toParts.pop_back ();

		std::string toDirPath = "/";
		for (const std::string &part : toParts)
			toDirPath = JoinPath (toDirPath, part);

		DirLocation toDir = ResolveDirectory (toDirPath);

		for (const ParsedEntry &existing : ReadDirectory (toDir))
		{
			if (existing.name == toName)
				throw Error ("an entry with that name already exists");
		}

		std::vector <std::string> fromParts = SplitPath (from);
		std::string fromName = fromParts.back ();
		fromParts.pop_back ();

		std::string fromDirPath = "/";
		for (const std::string &part : fromParts)
			fromDirPath = JoinPath (fromDirPath, part);

		// The allocation moves with the entry, so no data has to be copied.
		AddEntry (toDir, toName, entry.attributes, entry.firstCluster,
			entry.dataLength, entry.noFatChain);

		RemoveEntry (ResolveDirectory (fromDirPath), fromName);
	}

	void ExFatFs::Truncate (const std::string &path, uint64_t size)
	{
		if (!mounted_)
			throw Error ("the filesystem is not mounted");

		ParsedEntry entry = FindEntry (path);

		if ((entry.attributes & kAttrDirectory) != 0)
			throw Error ("a directory cannot be resized");

		if (size == entry.dataLength)
			return;

		std::vector <std::string> parts = SplitPath (path);
		std::string name = parts.back ();
		parts.pop_back ();

		std::string dirPath = "/";
		for (const std::string &part : parts)
			dirPath = JoinPath (dirPath, part);

		DirLocation dir = ResolveDirectory (dirPath);

		std::vector <uint32_t> chain = ReadChain (entry.firstCluster, clusterCount_ + 2,
			entry.noFatChain, entry.dataLength);

		uint64_t needed = (size + info_.clusterSize - 1) / info_.clusterSize;
		uint64_t have = chain.size ();

		bool noFatChain = entry.noFatChain;
		uint32_t firstCluster = entry.firstCluster;

		if (needed > have)
		{
			// Growing a contiguous allocation means turning it into a FAT chain
			// first, because the new clusters will not be adjacent.
			if (noFatChain)
			{
				for (size_t i = 0; i + 1 < chain.size (); i++)
					FatSet (chain[i], chain[i + 1]);

				if (!chain.empty ())
					FatSet (chain.back (), 0xFFFFFFFFu);

				noFatChain = false;
			}

			if (chain.empty ())
			{
				firstCluster = AllocateCluster ();
				chain.push_back (firstCluster);
			}

			uint32_t previous = chain.back ();

			for (uint64_t i = have; i < needed; i++)
			{
				uint32_t cluster = AllocateCluster ();
				FatSet (previous, cluster);
				previous = cluster;
				chain.push_back (cluster);
			}
		}
		else if (needed < have)
		{
			for (size_t i = static_cast <size_t> (needed); i < chain.size (); i++)
			{
				FatSet (chain[i], 0);
				BitmapSet (chain[i], false);
			}

			if (needed == 0)
			{
				firstCluster = 0;
			}
			else if (!noFatChain)
			{
				FatSet (chain[static_cast <size_t> (needed) - 1], 0xFFFFFFFFu);
			}
		}

		UpdateEntryAllocation (dir, name, firstCluster, size, noFatChain);
	}

	// --- helpers ---------------------------------------------------------------

	DirEntry ExFatFs::ToDirEntry (const ParsedEntry &entry)
	{
		DirEntry result;

		result.name = entry.name;
		result.isDirectory = (entry.attributes & kAttrDirectory) != 0;
		result.isReadOnly = (entry.attributes & kAttrReadOnly) != 0;
		result.isHidden = (entry.attributes & kAttrHidden) != 0;
		result.isSystem = (entry.attributes & kAttrSystem) != 0;
		result.size = result.isDirectory ? 0 : entry.dataLength;
		result.firstCluster = entry.firstCluster;
		result.modifiedTime = entry.modifiedTime;
		result.createdTime = entry.createdTime;
		result.accessedTime = entry.accessedTime;

		return result;
	}

	std::string ExFatFs::Utf16ToUtf8 (const uint8_t *bytes, size_t codeUnits)
	{
		std::string result;

		for (size_t i = 0; i < codeUnits; i++)
		{
			uint32_t unit = ReadLe16 (bytes + i * 2);

			// Combine a surrogate pair into one code point.
			if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < codeUnits)
			{
				uint32_t low = ReadLe16 (bytes + (i + 1) * 2);

				if (low >= 0xDC00 && low <= 0xDFFF)
				{
					unit = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
					i++;
				}
			}

			if (unit < 0x80)
			{
				result.push_back (static_cast <char> (unit));
			}
			else if (unit < 0x800)
			{
				result.push_back (static_cast <char> (0xC0 | (unit >> 6)));
				result.push_back (static_cast <char> (0x80 | (unit & 0x3F)));
			}
			else if (unit < 0x10000)
			{
				result.push_back (static_cast <char> (0xE0 | (unit >> 12)));
				result.push_back (static_cast <char> (0x80 | ((unit >> 6) & 0x3F)));
				result.push_back (static_cast <char> (0x80 | (unit & 0x3F)));
			}
			else
			{
				result.push_back (static_cast <char> (0xF0 | (unit >> 18)));
				result.push_back (static_cast <char> (0x80 | ((unit >> 12) & 0x3F)));
				result.push_back (static_cast <char> (0x80 | ((unit >> 6) & 0x3F)));
				result.push_back (static_cast <char> (0x80 | (unit & 0x3F)));
			}
		}

		return result;
	}
}
