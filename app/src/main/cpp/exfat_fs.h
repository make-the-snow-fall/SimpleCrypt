/*
	Read-only exFAT implementation used to browse the contents of a VeraCrypt
	container whose data area was formatted with exFAT.

	exFAT differs from FAT32 in three ways that matter here: the root directory
	is an ordinary cluster chain instead of a fixed area, a file is described by
	a set of 32-byte entries (file / stream extension / one or more name
	entries) rather than a single slot, and sizes and timestamps are 64-bit.
	There are no 8.3 short names, which removes the LFN machinery FAT needs.

	Only reading is implemented: listing, stat and file reads. Every mutating
	operation throws, so a volume can never be damaged by this code.
*/

#ifndef VC_EXFAT_FS_H
#define VC_EXFAT_FS_H

#include "fat_fs.h"

namespace fat
{
	class ExFatFs
	{
	public:
		explicit ExFatFs (const std::shared_ptr <BlockDevice> &device);
		~ExFatFs ();

		// Parses the volume boot record. Throws fat::Error when the data area
		// does not contain a valid exFAT filesystem.
		void Mount ();

		const FsInfo &Info () const { return info_; }

		std::vector <DirEntry> ListDirectory (const std::string &path);
		bool Exists (const std::string &path);
		DirEntry Stat (const std::string &path);

		// exFAT support is read-only.
		void CreateFile (const std::string &path);
		void CreateDirectory (const std::string &path);
		void Delete (const std::string &path, bool recursive);
		void Rename (const std::string &from, const std::string &to);
		void Truncate (const std::string &path, uint64_t size);
		// Overwrites bytes inside an existing file. The file size, its directory
		// entry, the FAT and the allocation bitmap all stay untouched, so this
		// cannot corrupt the volume.
		void WriteFile (const std::string &path, uint64_t offset,
			const uint8_t *buffer, size_t length);

		uint64_t FileSize (const std::string &path);
		size_t ReadFile (const std::string &path, uint64_t offset,
			uint8_t *buffer, size_t length);

		uint64_t FreeBytes ();
		void Flush ();

	private:
		struct ParsedEntry
		{
			std::string name;
			uint16_t attributes;
			uint32_t firstCluster;
			uint64_t dataLength;
			uint64_t validDataLength;
			// A contiguous file does not get an entry in the FAT at all: its
			// clusters are simply consecutive, which is what the NoFatChain flag
			// in the stream extension says.
			bool noFatChain;
			uint64_t createdTime;
			uint64_t modifiedTime;
			uint64_t accessedTime;
		};

		struct DirLocation
		{
			uint32_t firstCluster;
			bool noFatChain;
			uint64_t dataLength;
		};

		// --- raw device helpers ------------------------------------------------
		void ReadDevice (uint64_t offset, void *buffer, size_t length);
		void WriteDevice (uint64_t offset, const void *buffer, size_t length);
		uint64_t ClusterOffset (uint32_t cluster) const;

		// --- FAT table ---------------------------------------------------------
		std::vector <uint8_t> LoadFatSector (uint64_t sectorIndex);
		void StoreFatSector (uint64_t sectorIndex, const std::vector <uint8_t> &data);
		uint32_t FatGet (uint32_t cluster);
		void FatSet (uint32_t cluster, uint32_t value);
		bool IsEndOfChain (uint32_t value) const;
		std::vector <uint32_t> ReadChain (uint32_t firstCluster, uint64_t maxClusters,
			bool noFatChain, uint64_t dataLength);
		void FlushFat ();

		// --- allocation bitmap -------------------------------------------------
		void LoadAllocationBitmap ();
		bool BitmapGet (uint32_t cluster) const;
		void BitmapSet (uint32_t cluster, bool allocated);
		void FlushBitmap ();

		// --- cluster allocation ------------------------------------------------
		uint32_t AllocateCluster ();
		void FreeChain (uint32_t firstCluster, bool noFatChain, uint64_t dataLength);
		void ZeroCluster (uint32_t cluster);

		// --- directories -------------------------------------------------------
		DirLocation ResolveDirectory (const std::string &path);
		std::vector <uint8_t> ReadDirectoryBytes (const DirLocation &dir);
		std::vector <ParsedEntry> ReadDirectory (const DirLocation &dir);
		ParsedEntry FindEntry (const std::string &path);
		void WriteDirectoryBytes (const DirLocation &dir, const std::vector <uint8_t> &bytes);
		size_t FindFreeRun (const std::vector <uint8_t> &bytes, size_t needed) const;
		void ExtendDirectory (DirLocation &dir, std::vector <uint8_t> &bytes);

		// --- entry set construction --------------------------------------------
		std::vector <uint8_t> BuildEntrySet (const std::string &name, uint16_t attributes,
			uint32_t firstCluster, uint64_t dataLength, bool noFatChain) const;
		void AddEntry (const DirLocation &dir, const std::string &name, uint16_t attributes,
			uint32_t firstCluster, uint64_t dataLength, bool noFatChain);
		void RemoveEntry (const DirLocation &dir, const std::string &name);
		void UpdateEntryAllocation (const DirLocation &dir, const std::string &name,
			uint32_t firstCluster, uint64_t dataLength, bool noFatChain);

		void LoadUpcaseTable ();
		uint16_t UpcaseUnit (uint16_t unit) const;
		static std::string ParseEntrySetName (const uint8_t *slots, size_t entryCount);

		static std::vector <std::string> SplitPath (const std::string &path);
		static std::string JoinPath (const std::string &dir, const std::string &name);
		static std::string Utf16ToUtf8 (const uint8_t *bytes, size_t codeUnits);
		static std::vector <uint16_t> Utf8ToUtf16 (const std::string &text);
		static uint16_t ComputeSetChecksum (const uint8_t *entries, size_t entryCount);
		uint16_t ComputeNameHash (const std::vector <uint16_t> &nameUnits) const;
		static uint32_t UnixToFatTime (uint64_t unixTime);
		static DirEntry ToDirEntry (const ParsedEntry &entry);

		std::shared_ptr <BlockDevice> device_;
		FsInfo info_;
		bool mounted_;

		uint64_t fatOffset_;             // in sectors
		uint64_t fatLength_;             // in sectors
		uint64_t clusterHeapOffset_;     // in sectors
		uint32_t clusterCount_;
		uint32_t rootCluster_;

		std::map <uint64_t, std::vector <uint8_t> > fatCache_;
		std::set <uint64_t> fatDirty_;
		std::deque <uint64_t> fatLru_;
		size_t fatMaxCachedSectors_;

		// Allocation bitmap, loaded from the 0x81 entry in the root directory.
		std::vector <uint8_t> bitmap_;
		uint32_t bitmapCluster_;
		uint64_t bitmapLength_;
		bool bitmapDirty_;

		// Up-case table from the 0x82 entry; the name hash is computed over the
		// up-cased name, so it has to match the volume's own table.
		std::vector <uint16_t> upcaseTable_;
	};
}

#endif // VC_EXFAT_FS_H
