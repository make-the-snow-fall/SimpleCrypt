#include "vc_vera_headers.h"

#include "vc_raw_volume.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <typeinfo>
#include <unistd.h>

#include <atomic>
#include <cstring>

namespace vcandroid
{
	namespace
	{
		std::atomic <bool> g_volumeReadOnly (false);
	}

	void SetVolumeReadOnly (bool readOnly)
	{
		g_volumeReadOnly.store (readOnly);
	}

	bool IsVolumeReadOnly ()
	{
		return g_volumeReadOnly.load ();
	}

	namespace
	{
		VeraCrypt::EncryptionAlgorithm *AlgorithmOf (void *pointer)
		{
			return static_cast <VeraCrypt::EncryptionAlgorithm *> (pointer);
		}

		std::string ToHex (const uint8_t *data, size_t length)
		{
			static const char digits[] = "0123456789abcdef";
			std::string result;
			result.reserve (length * 2);

			for (size_t i = 0; i < length; i++)
			{
				uint8_t byte = data[i];
				result.push_back (digits[byte >> 4]);
				result.push_back (digits[byte & 0x0F]);
			}

			return result;
		}

		// dm-crypt has no way to express a cipher chain, so only single ciphers
		// can be handed to the kernel. An empty result means "not supported".
		std::string DmCipherName (const std::string &veracryptName)
		{
			if (veracryptName.find ('-') != std::string::npos)
				return std::string ();

			if (veracryptName == "AES")        return "aes-xts-plain64";
			if (veracryptName == "Serpent")    return "serpent-xts-plain64";
			if (veracryptName == "Twofish")    return "twofish-xts-plain64";
			if (veracryptName == "Camellia")   return "camellia-xts-plain64";
			if (veracryptName == "Kuznyechik") return "kuznyechik-xts-plain64";

			return std::string ();
		}
	}

	std::shared_ptr <RawVolume> RawVolume::Open (
		const std::shared_ptr <RawBlockDevice> &device,
		const std::vector <uint8_t> &password,
		int pim,
		bool useBackupHeader)
	{
		if (!device)
			throw VeraCrypt::ParameterIncorrect (SRC_POS);

		uint64_t hostSize = device->Size ();
		VeraCrypt::VolumePassword volumePassword (password.data (), password.size ());

		VeraCrypt::VolumeLayoutList layouts =
			VeraCrypt::VolumeLayout::GetAvailableLayouts (VeraCrypt::VolumeType::Unknown);

		bool skipV1Normal = false;

		for (VeraCrypt::VolumeLayoutList::iterator it = layouts.begin (); it != layouts.end (); ++it)
		{
			std::shared_ptr <VeraCrypt::VolumeLayout> layout = *it;

			// System encryption stores its header on the host drive, not in the
			// volume itself; that is out of scope here.
			if (layout->HasDriveHeader ())
				continue;

			if (useBackupHeader && !layout->HasBackupHeader ())
				continue;

			if (skipV1Normal && typeid (*layout) == typeid (VeraCrypt::VolumeLayoutV1Normal))
				continue;

			int headerOffset = useBackupHeader ? layout->GetBackupHeaderOffset () : layout->GetHeaderOffset ();
			uint32_t headerSize = layout->GetHeaderSize ();

			uint64_t absoluteOffset = headerOffset >= 0
				? (uint64_t) headerOffset
				: hostSize - (uint64_t) (-headerOffset);

			if (absoluteOffset + headerSize > hostSize)
				continue;

			VeraCrypt::SecureBuffer headerBuffer (headerSize);
			device->Read (absoluteOffset, headerBuffer.Ptr (), headerSize);

			VeraCrypt::EncryptionAlgorithmList algorithms = layout->GetSupportedEncryptionAlgorithms ();
			VeraCrypt::EncryptionModeList modes = layout->GetSupportedEncryptionModes ();

			if (typeid (*layout) == typeid (VeraCrypt::VolumeLayoutV2Normal))
			{
				// V1 and V2 normal layouts share the header location, so V2 has to
				// be tried with every algorithm and mode.
				skipV1Normal = true;
				algorithms = VeraCrypt::EncryptionAlgorithm::GetAvailableAlgorithms ();
				modes = VeraCrypt::EncryptionMode::GetAvailableModes ();
			}

			std::shared_ptr <VeraCrypt::VolumeHeader> header = layout->GetHeader ();

			if (!header->Decrypt (headerBuffer, volumePassword, pim,
				std::shared_ptr <VeraCrypt::Pkcs5Kdf> (),
				layout->GetSupportedKeyDerivationFunctions (),
				algorithms, modes))
			{
				continue;
			}

			// A V1 volume opened through the V2 layout must be re-interpreted.
			if (typeid (*layout) == typeid (VeraCrypt::VolumeLayoutV2Normal)
				&& header->GetRequiredMinProgramVersion () < 0x10b)
			{
				layout.reset (new VeraCrypt::VolumeLayoutV1Normal ());
				header->SetSize (layout->GetHeaderSize ());
				layout->SetHeader (header);
			}

			std::shared_ptr <RawVolume> volume (new RawVolume ());
			volume->device_ = device;
			volume->dataOffset_ = layout->GetDataOffset (hostSize);

			volume->info_.hostSize = hostSize;
			volume->info_.dataSize = layout->GetDataSize (hostSize);
			volume->info_.sectorSize = header->GetSectorSize ();
			volume->info_.encryptedAreaStart = header->GetEncryptedAreaStart ();
			volume->info_.encryptedAreaLength = header->GetEncryptedAreaLength ();
			volume->info_.pim = pim;
			volume->info_.headerCreationTime = header->GetHeaderCreationTime ();
			volume->info_.volumeCreationTime = header->GetVolumeCreationTime ();
			volume->info_.masterKeyVulnerable = header->IsMasterKeyVulnerable ();
			volume->info_.type = header->GetHiddenVolumeDataSize () != 0 ? "hidden" : "normal";
			volume->info_.version = VeraCrypt::Version::String ();

			volume->info_.dataOffset = volume->dataOffset_;

			std::shared_ptr <VeraCrypt::EncryptionAlgorithm> algorithm = header->GetEncryptionAlgorithm ();
			volume->info_.cipher = VeraCrypt::StringConverter::ToSingle (algorithm->GetName ());
			// Has to follow the cipher assignment, since the dm-crypt name is
			// derived from it.
			volume->info_.dmCipher = DmCipherName (volume->info_.cipher);

			// XTS takes the encryption key followed by the tweak key. The buffer
			// covers the whole key area, so the real length comes from the
			// algorithm: handing dm-crypt the padded size makes it reject the
			// table.
			size_t xtsKeySize = algorithm->GetKeySize () * 2;
			const VeraCrypt::SecureBuffer &dataKey = header->GetDataAreaKey ();

			if (dataKey.Size () < xtsKeySize)
				throw VeraCrypt::ParameterIncorrect (SRC_POS);

			volume->info_.xtsKeyHex = ToHex (dataKey.Ptr (), xtsKeySize);

			std::shared_ptr <VeraCrypt::Pkcs5Kdf> kdf = header->GetPkcs5Kdf ();
			volume->info_.kdf = kdf ? VeraCrypt::StringConverter::ToSingle (kdf->GetName ()) : "";

			// The header owns the data area key and the configured mode, so it has
			// to outlive the volume.
			volume->algorithmHolder_ = header;
			volume->algorithm_ = algorithm.get ();

			return volume;
		}

		throw VeraCrypt::PasswordIncorrect (SRC_POS);
	}

	void RawVolume::ReadData (uint64_t offset, uint8_t *buffer, size_t length)
	{
		if (length == 0)
			return;

		uint64_t sectorSize = info_.sectorSize;

		if (offset % sectorSize != 0 || length % sectorSize != 0)
			throw fat::Error ("data area access must be sector aligned");

		if (offset + length > info_.dataSize)
			throw fat::Error ("read beyond the end of the volume data area");

		device_->Read (dataOffset_ + offset, buffer, length);

		AlgorithmOf (algorithm_)->DecryptSectors (buffer,
			(dataOffset_ + offset) / sectorSize,
			length / sectorSize,
			(size_t) sectorSize);
	}

	void RawVolume::WriteData (uint64_t offset, const uint8_t *buffer, size_t length)
	{
		if (length == 0)
			return;

		uint64_t sectorSize = info_.sectorSize;

		if (offset % sectorSize != 0 || length % sectorSize != 0)
			throw fat::Error ("data area access must be sector aligned");

		if (offset + length > info_.dataSize)
			throw fat::Error ("write beyond the end of the volume data area");

		// XTS works in place, so encrypt a copy and push it to the device.
		std::vector <uint8_t> ciphertext (buffer, buffer + length);

		AlgorithmOf (algorithm_)->EncryptSectors (ciphertext.data (),
			(dataOffset_ + offset) / sectorSize,
			length / sectorSize,
			(size_t) sectorSize);

		device_->Write (dataOffset_ + offset, ciphertext.data (), ciphertext.size ());
	}

	// --- encrypted block device ------------------------------------------------

	namespace
	{
		// Widens a byte range to whole sectors and validates it against the
		// data area.
		void AlignRange (uint64_t dataSize, uint64_t sectorSize, uint64_t offset, size_t length,
			uint64_t &start, uint64_t &end)
		{
			if (length == 0)
			{
				start = offset;
				end = offset;
				return;
			}

			if (offset + length > dataSize)
				throw fat::Error ("access beyond the end of the volume data area");

			start = (offset / sectorSize) * sectorSize;
			end = ((offset + length + sectorSize - 1) / sectorSize) * sectorSize;

			if (end > dataSize)
				throw fat::Error ("the volume data area ends in the middle of a sector");
		}
	}

	void EncryptedVolumeBlockDevice::Read (uint64_t offset, void *buffer, size_t length)
	{
		if (length == 0)
			return;

		uint64_t start;
		uint64_t end;
		AlignRange (volume_->DataSize (), volume_->SectorSize (), offset, length, start, end);

		std::vector <uint8_t> aligned ((size_t) (end - start));
		volume_->ReadData (start, aligned.data (), aligned.size ());

		memcpy (buffer, aligned.data () + (offset - start), length);
	}

	void EncryptedVolumeBlockDevice::Write (uint64_t offset, const void *buffer, size_t length)
	{
		if (IsVolumeReadOnly ())
			throw fat::Error ("the volume is opened read-only");

		if (length == 0)
			return;

		uint64_t start;
		uint64_t end;
		AlignRange (volume_->DataSize (), volume_->SectorSize (), offset, length, start, end);

		size_t alignedLength = (size_t) (end - start);
		std::vector <uint8_t> aligned (alignedLength);

		bool partial = (offset != start) || (length != alignedLength);

		if (partial)
			volume_->ReadData (start, aligned.data (), alignedLength);
		else
			memset (aligned.data (), 0, alignedLength);

		memcpy (aligned.data () + (offset - start), buffer, length);

		volume_->WriteData (start, aligned.data (), alignedLength);
	}

	// --- file backed raw device ----------------------------------------------

	FileRawBlockDevice::FileRawBlockDevice (const std::string &path)
		: handle_ (-1), size_ (0)
	{
		handle_ = open (path.c_str (), O_RDWR);

		if (handle_ == -1)
			handle_ = open (path.c_str (), O_RDONLY);

		if (handle_ == -1)
			throw fat::Error ("unable to open " + path);

		struct stat statData;

		if (fstat (handle_, &statData) != 0)
		{
			close (handle_);
			handle_ = -1;
			throw fat::Error ("unable to stat " + path);
		}

		size_ = (uint64_t) statData.st_size;
	}

	FileRawBlockDevice::~FileRawBlockDevice ()
	{
		if (handle_ != -1)
			close (handle_);
	}

	void FileRawBlockDevice::Read (uint64_t offset, uint8_t *buffer, size_t length)
	{
		if (offset + length > size_)
			throw fat::Error ("read beyond the end of the host file");

		size_t done = 0;

		while (done < length)
		{
			ssize_t read = pread (handle_, buffer + done, length - done, (off_t) (offset + done));

			if (read <= 0)
				throw fat::Error ("short read from the host file");

			done += (size_t) read;
		}
	}

	void FileRawBlockDevice::Write (uint64_t offset, const uint8_t *buffer, size_t length)
	{
		if (IsVolumeReadOnly ())
			throw fat::Error ("the volume is opened read-only");

		if (offset + length > size_)
			throw fat::Error ("write beyond the end of the host file");

		size_t done = 0;

		while (done < length)
		{
			ssize_t written = pwrite (handle_, buffer + done, length - done, (off_t) (offset + done));

			if (written <= 0)
				throw fat::Error ("short write to the host file");

			done += (size_t) written;
		}
	}

	DescriptorRawBlockDevice::DescriptorRawBlockDevice (int borrowedHandle, uint64_t sizeHint)
		: handle_ (-1), size_ (0), writable_ (false)
	{
		int descriptor = dup (borrowedHandle);

		if (descriptor == -1)
			throw fat::Error ("unable to duplicate the selected SAF document descriptor");

		auto fail = [descriptor] (const char *message)
		{
			close (descriptor);
			throw fat::Error (message);
		};

		int flags = fcntl (descriptor, F_GETFL);
		if (flags == -1)
			fail ("unable to inspect the selected SAF document descriptor");

		off_t currentOffset = lseek (descriptor, 0, SEEK_CUR);
		if (currentOffset == (off_t) -1)
			fail ("the selected SAF document does not support random access");

		struct stat statData;
		if (fstat (descriptor, &statData) != 0)
			fail ("unable to read the selected SAF document size");

		if (statData.st_size > 0)
			size_ = (uint64_t) statData.st_size;
		else if (sizeHint > 0)
			size_ = sizeHint;
		else
		{
			off_t endOffset = lseek (descriptor, 0, SEEK_END);
			if (endOffset == (off_t) -1)
				fail ("the selected SAF document size is unavailable");

			size_ = (uint64_t) endOffset;
		}

		if (lseek (descriptor, currentOffset, SEEK_SET) == (off_t) -1)
			fail ("unable to restore the selected SAF document position");

		if (size_ == 0)
			fail ("the selected SAF document is empty");

		writable_ = (flags & O_ACCMODE) != O_RDONLY;
		handle_ = descriptor;
	}

	DescriptorRawBlockDevice::~DescriptorRawBlockDevice ()
	{
		if (handle_ != -1)
			close (handle_);
	}

	void DescriptorRawBlockDevice::Read (uint64_t offset, uint8_t *buffer, size_t length)
	{
		if (offset > size_ || length > size_ - offset)
			throw fat::Error ("read beyond the end of the selected SAF document");

		size_t done = 0;
		while (done < length)
		{
			ssize_t count = pread (handle_, buffer + done, length - done, (off_t) (offset + done));
			if (count <= 0)
				throw fat::Error ("unable to read the selected SAF document at this offset");
			done += (size_t) count;
		}
	}

	void DescriptorRawBlockDevice::Write (uint64_t offset, const uint8_t *buffer, size_t length)
	{
		if (IsVolumeReadOnly () || !writable_)
			throw fat::Error ("the selected SAF document is read-only");

		if (offset > size_ || length > size_ - offset)
			throw fat::Error ("write beyond the end of the selected SAF document");

		size_t done = 0;
		while (done < length)
		{
			ssize_t count = pwrite (handle_, buffer + done, length - done, (off_t) (offset + done));
			if (count <= 0)
				throw fat::Error ("unable to write the selected SAF document at this offset");
			done += (size_t) count;
		}
	}
}
