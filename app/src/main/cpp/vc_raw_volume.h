/*
 A VeraCrypt volume backend that works on top of an arbitrary raw block device.

 The upstream VeraCrypt::Volume class is hard-wired to Platform::File, whose
 methods are not virtual, so it cannot be pointed at something that is not a
 POSIX file. This backend instead reuses the portable building blocks:

   VolumeLayout   - where the header and the data area live
   VolumeHeader   - PKCS5 key derivation, header decryption, XTS key setup
   EncryptionAlgorithm::DecryptSectors / EncryptSectors - data area

 Everything below is expressed with fat::BlockDevice, which is exactly what the
 FAT layer already consumes, so a volume can sit on a USB mass storage device,
 a plain file, or anything else that can read and write sectors.
*/

#ifndef VC_RAW_VOLUME_H
#define VC_RAW_VOLUME_H

#include "fat_fs.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace vcandroid
{
	// When set, every write to an opened volume is refused. Reading, listing and
	// exporting keep working, so a volume can be inspected with no risk of
	// modifying it. The check lives at the block device layer, so it covers
	// every write path of both filesystem implementations.
	void SetVolumeReadOnly (bool readOnly);
	bool IsVolumeReadOnly ();

	// Unencrypted sector access to the host of a volume.
	class RawBlockDevice
	{
	public:
		virtual ~RawBlockDevice () { }

		virtual uint64_t Size () const = 0;
		virtual uint32_t SectorSize () const = 0;
		virtual void Read (uint64_t offset, uint8_t *buffer, size_t length) = 0;
		virtual void Write (uint64_t offset, const uint8_t *buffer, size_t length) = 0;
	};

	struct RawVolumeInfo
	{
		std::string cipher;
		std::string kdf;
		std::string type;              // "normal" / "hidden"
		uint64_t dataSize;
		uint64_t hostSize;
		uint64_t encryptedAreaStart;
		uint64_t encryptedAreaLength;
		uint32_t sectorSize;
		int pim;
		uint64_t headerCreationTime;
		uint64_t volumeCreationTime;
		bool masterKeyVulnerable;
		std::string version;

		// Everything the kernel's dm-crypt needs to take the volume over: the XTS
		// key in hex, the cipher name it understands, and where the data area
		// starts on the host device. dmCipher stays empty when the volume uses a
		// cipher chain, which dm-crypt cannot express.
		uint64_t dataOffset;
		std::string xtsKeyHex;
		std::string dmCipher;

		RawVolumeInfo ()
			: dataSize (0), hostSize (0), encryptedAreaStart (0), encryptedAreaLength (0),
			  sectorSize (0), pim (0), headerCreationTime (0), volumeCreationTime (0),
			  masterKeyVulnerable (false), dataOffset (0)
		{
		}
	};

	class RawVolume
	{
	public:
		// Tries every supported layout and key derivation function, mirroring
		// Volume::Open. Throws VeraCrypt::PasswordIncorrect when nothing matches,
		// which is indistinguishable from a wrong password by design.
		static std::shared_ptr <RawVolume> Open (
			const std::shared_ptr <RawBlockDevice> &device,
			const std::vector <uint8_t> &password,
			int pim,
			bool useBackupHeader);

		const RawVolumeInfo &Info () const { return info_; }

		uint64_t DataSize () const { return info_.dataSize; }
		uint32_t SectorSize () const { return info_.sectorSize; }

		// Plaintext access to the data area. Offsets are relative to the start
		// of the data area and must be sector aligned.
		void ReadData (uint64_t offset, uint8_t *buffer, size_t length);
		void WriteData (uint64_t offset, const uint8_t *buffer, size_t length);

	private:
		RawVolume () { }

		std::shared_ptr <RawBlockDevice> device_;
		RawVolumeInfo info_;
		// Kept alive because the encryption algorithm owns the data area key.
		std::shared_ptr <void> algorithmHolder_;
		void *algorithm_;
		uint64_t dataOffset_;
	};

	// Exposes the decrypted data area of a RawVolume as a fat::BlockDevice.
	// RawVolume only accepts sector aligned access, so this class widens every
	// request to whole sectors and copies the interesting part out, exactly like
	// the block device that sits on top of VeraCrypt::Volume.
	class EncryptedVolumeBlockDevice : public fat::BlockDevice
	{
	public:
		explicit EncryptedVolumeBlockDevice (const std::shared_ptr <RawVolume> &volume)
			: volume_ (volume)
		{
		}

		virtual uint64_t Size () const { return volume_->DataSize (); }

		virtual void Read (uint64_t offset, void *buffer, size_t length);
		virtual void Write (uint64_t offset, const void *buffer, size_t length);

	private:
		std::shared_ptr <RawVolume> volume_;
	};

	// Raw block device backed by a POSIX file, used by the tests and as the
	// fallback when a container file should go through this backend.
	class FileRawBlockDevice : public RawBlockDevice
	{
	public:
		explicit FileRawBlockDevice (const std::string &path);
		virtual ~FileRawBlockDevice ();

		virtual uint64_t Size () const { return size_; }
		virtual uint32_t SectorSize () const { return 512; }
		virtual void Read (uint64_t offset, uint8_t *buffer, size_t length);
		virtual void Write (uint64_t offset, const uint8_t *buffer, size_t length);

	private:
		int handle_;
		uint64_t size_;
	};

	// Raw block device backed by a seekable descriptor granted by the Android
	// Storage Access Framework. The descriptor is duplicated and owned here.
	class DescriptorRawBlockDevice : public RawBlockDevice
	{
	public:
		DescriptorRawBlockDevice (int borrowedHandle, uint64_t sizeHint);
		virtual ~DescriptorRawBlockDevice ();

		virtual uint64_t Size () const { return size_; }
		virtual uint32_t SectorSize () const { return 512; }
		virtual void Read (uint64_t offset, uint8_t *buffer, size_t length);
		virtual void Write (uint64_t offset, const uint8_t *buffer, size_t length);

	private:
		int handle_;
		uint64_t size_;
		bool writable_;
	};
}

#endif // VC_RAW_VOLUME_H
