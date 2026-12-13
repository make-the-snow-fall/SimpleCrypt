/*
 Minimal FAT12/FAT16/FAT32 implementation used to browse the contents of a
 VeraCrypt container without mounting it.

 The block device is the decrypted data area of an opened volume, so every
 read and write goes through VeraCrypt's XTS sector encryption.

 Supported: directory listing, stat, read, write, truncate, create file,
 mkdir, delete, rename. Long file names (VFAT LFN) are read and written.
 Not supported: FAT extended attributes, sparse files, ACLs, and anything
 that needs a real kernel driver.
*/

#ifndef VC_FAT_FS_H
#define VC_FAT_FS_H

#include <cstdint>
#include <cstddef>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace fat
{
	// Random access storage the filesystem lives on.
	class BlockDevice
	{
	public:
		virtual ~BlockDevice () { }

		virtual uint64_t Size () const = 0;
		virtual void Read (uint64_t offset, void *buffer, size_t length) = 0;
		virtual void Write (uint64_t offset, const void *buffer, size_t length) = 0;
	};

	class Error : public std::runtime_error
	{
	public:
		Error (const std::string &message) : std::runtime_error (message) { }
	};

	enum class FatType
	{
		Fat12,
		Fat16,
		Fat32,
		ExFat                      // parsed by ExFatFs, not by FatFs
	};

	struct FsInfo
	{
		FatType type;
		std::string typeName;          // "FAT12", "FAT16", "FAT32"
		std::string volumeLabel;
		uint32_t bytesPerSector;
		uint32_t sectorsPerCluster;
		uint32_t clusterSize;
		uint32_t reservedSectors;
		uint32_t fatCount;
		uint64_t fatSizeBytes;
		uint32_t rootEntryCount;
		uint64_t totalSectors;
		uint64_t totalClusters;
		uint64_t dataStartSector;
		uint32_t rootCluster;          // FAT32 only
		uint64_t totalBytes;
	};

	struct DirEntry
	{
		std::string name;
		bool isDirectory;
		bool isReadOnly;
		bool isHidden;
		bool isSystem;
		uint64_t size;
		uint32_t firstCluster;
		uint64_t modifiedTime;         // seconds since the Unix epoch, UTC
		uint64_t createdTime;
		uint64_t accessedTime;
	};

	class FatFs
	{
	public:
		explicit FatFs (const std::shared_ptr <BlockDevice> &device);
		~FatFs ();

		// Parses the boot sector and prepares the FAT cache. Throws fat::Error
		// when the data area does not contain a supported FAT filesystem.
		void Mount ();

		const FsInfo &Info () const { return info_; }

		std::vector <DirEntry> ListDirectory (const std::string &path);
		bool Exists (const std::string &path);
		DirEntry Stat (const std::string &path);

		void CreateFile (const std::string &path);
		void CreateDirectory (const std::string &path);
		void Delete (const std::string &path, bool recursive);
		void Rename (const std::string &from, const std::string &to);
		void Truncate (const std::string &path, uint64_t size);

		uint64_t FileSize (const std::string &path);
		size_t ReadFile (const std::string &path, uint64_t offset, uint8_t *buffer, size_t length);
		void WriteFile (const std::string &path, uint64_t offset, const uint8_t *buffer, size_t length);

		uint64_t FreeBytes ();
		void Flush ();

	private:
		struct RawSlot
		{
			std::vector <uint8_t> bytes;   // 32 bytes
			uint64_t sector;               // absolute sector holding the slot
			size_t offsetInSector;
		};

		struct FoundEntry
		{
			std::string name;
			std::vector <uint8_t> shortEntry;
			size_t shortIndex;             // index into the slot vector
			size_t firstIndex;             // first LFN slot, == shortIndex if none
			size_t slotCount;              // LFN slots + short entry
		};

		struct DirLocation
		{
			bool isRoot;
			uint32_t firstCluster;         // FAT32 root or a subdirectory
			uint64_t fixedStartSector;     // FAT12/16 root directory
			uint32_t fixedSectorCount;
		};

		// --- raw device helpers ------------------------------------------------
		void ReadDevice (uint64_t offset, void *buffer, size_t length);
		void WriteDevice (uint64_t offset, const void *buffer, size_t length);
		uint64_t ClusterOffset (uint32_t cluster) const;

		// --- FAT table ---------------------------------------------------------
		std::vector <uint8_t> LoadFatSector (uint64_t sectorIndex);
		void StoreFatSector (uint64_t sectorIndex, const std::vector <uint8_t> &data);
		void FatRead (uint64_t offset, uint8_t *buffer, size_t length);
		void FatWrite (uint64_t offset, const uint8_t *buffer, size_t length);
		void FlushFat ();
		uint32_t FatGet (uint32_t cluster);
		void FatSet (uint32_t cluster, uint32_t value);
		bool IsEndOfChain (uint32_t value) const;
		bool IsBadCluster (uint32_t value) const;
		bool IsFreeCluster (uint32_t value) const;
		uint32_t AllocateCluster (uint32_t previousCluster);
		void FreeChain (uint32_t firstCluster);
		std::vector <uint32_t> ReadChain (uint32_t firstCluster);
		void ZeroCluster (uint32_t cluster);

		// --- directories -------------------------------------------------------
		DirLocation RootLocation () const;
		DirLocation ResolveDirectory (const std::string &path);
		std::vector <RawSlot> ReadSlots (const DirLocation &dir);
		void WriteSlot (const RawSlot &slot);
		std::vector <FoundEntry> DecodeSlots (const std::vector <RawSlot> &slots);
		FoundEntry FindInSlots (const std::vector <RawSlot> &slots, const std::string &name);
		std::vector <std::string> ShortNamesOf (const std::vector <FoundEntry> &entries);
		void AppendEntry (const DirLocation &dir, const std::string &name, uint8_t attributes,
			uint32_t firstCluster, uint64_t fileSize);
		void UpdateEntry (const DirLocation &dir, const std::string &name,
			const std::vector <uint8_t> &shortEntry);
		void RemoveEntry (const DirLocation &dir, const std::string &name);
		void ExtendDirectory (const DirLocation &dir, std::vector <RawSlot> &slots);

		DirEntry ToDirEntry (const FoundEntry &entry) const;
		std::vector <std::vector <uint8_t> > BuildEntrySlots (const std::string &name,
			const std::vector <std::string> &existingShortNames, uint8_t attributes,
			uint32_t firstCluster, uint64_t fileSize);
		std::string GenerateShortName (const std::string &name,
			const std::vector <std::string> &existingShortNames);
		static std::string ShortNameFromEntry (const std::vector <uint8_t> &shortEntry);
		static std::string SanitizeShortPart (const std::string &value);

		static std::vector <std::string> SplitPath (const std::string &path);
		static std::string JoinPath (const std::string &dir, const std::string &name);
		static std::string ParentPath (const std::string &path);
		static std::string BaseName (const std::string &path);
		static std::string ToUpperAscii (const std::string &value);
		static bool EqualsIgnoreCase (const std::string &a, const std::string &b);

		static std::string Utf16ToUtf8 (const std::vector <uint16_t> &chars);
		static std::vector <uint16_t> Utf8ToUtf16 (const std::string &text);
		static uint8_t ShortNameChecksum (const uint8_t *shortName);

		static uint64_t FatTimeToUnix (uint16_t date, uint16_t time, uint8_t tenths);
		static void UnixToFatTime (uint64_t unixTime, uint16_t &date, uint16_t &time);
		static uint64_t Now ();

		std::shared_ptr <BlockDevice> device_;
		FsInfo info_;
		bool mounted_;

		uint64_t fatStartSector_;
		uint64_t fatSectorCount_;
		bool fatFullyCached_;
		uint32_t fsInfoSector_;

		std::map <uint64_t, std::vector <uint8_t> > fatCache_;
		std::set <uint64_t> fatDirty_;
		std::deque <uint64_t> fatLru_;
		size_t fatMaxCachedSectors_;
		uint32_t nextFreeCluster_;
	};
}

#endif // VC_FAT_FS_H
