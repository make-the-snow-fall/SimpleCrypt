/*
 JNI entry points for VeraCrypt volume operations.

 All functions live in io.github.make_the_snow_fall.snowvault.vc.VeraCryptNative. Errors are reported
 by throwing io.github.make_the_snow_fall.snowvault.vc.VcException with a stable numeric code.
*/

#include "vc_vera_headers.h"

#include "vc_android_core.h"
#include "vc_jni_util.h"
#include "vc_root_mount.h"
#include "vc_session.h"

#include <cctype>
#include <chrono>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>

using namespace vcandroid;

namespace
{
	bool EqualsIgnoreCase (const std::string &a, const std::string &b)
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

	std::shared_ptr <VeraCrypt::VolumePassword> MakePassword (const std::vector <uint8_t> &bytes)
	{
		return std::shared_ptr <VeraCrypt::VolumePassword> (
			new VeraCrypt::VolumePassword (bytes.data (), bytes.size ()));
	}

	std::shared_ptr <VeraCrypt::KeyfileList> MakeKeyfiles (const std::vector <std::string> &paths)
	{
		if (paths.empty ())
			return std::shared_ptr <VeraCrypt::KeyfileList> ();

		std::shared_ptr <VeraCrypt::KeyfileList> keyfiles (new VeraCrypt::KeyfileList ());

		for (size_t i = 0; i < paths.size (); i++)
		{
			keyfiles->push_back (std::shared_ptr <VeraCrypt::Keyfile> (
				new VeraCrypt::Keyfile (VeraCrypt::FilesystemPath (Utf8ToWide (paths[i])))));
		}

		return keyfiles;
	}

	std::shared_ptr <VeraCrypt::EncryptionAlgorithm> SelectCipher (const std::string &name)
	{
		VeraCrypt::EncryptionAlgorithmList algorithms = VeraCrypt::EncryptionAlgorithm::GetAvailableAlgorithms ();

		for (VeraCrypt::EncryptionAlgorithmList::iterator it = algorithms.begin (); it != algorithms.end (); ++it)
		{
			std::shared_ptr <VeraCrypt::EncryptionAlgorithm> algorithm = *it;

			if (EqualsIgnoreCase (WideToUtf8 (algorithm->GetName ()), name)
				|| EqualsIgnoreCase (WideToUtf8 (algorithm->GetName (true)), name))
			{
				return algorithm;
			}
		}

		throw VeraCrypt::ParameterIncorrect (SRC_POS);
	}

	std::shared_ptr <VeraCrypt::Pkcs5Kdf> SelectKdf (const std::string &name)
	{
		VeraCrypt::Pkcs5KdfList algorithms = VeraCrypt::Pkcs5Kdf::GetAvailableAlgorithms ();

		for (VeraCrypt::Pkcs5KdfList::iterator it = algorithms.begin (); it != algorithms.end (); ++it)
		{
			std::shared_ptr <VeraCrypt::Pkcs5Kdf> kdf = *it;

			if (EqualsIgnoreCase (WideToUtf8 (kdf->GetName ()), name))
				return kdf;
		}

		throw VeraCrypt::ParameterIncorrect (SRC_POS);
	}

	std::shared_ptr <Session> RequireSession (JNIEnv *env, jlong handle)
	{
		std::shared_ptr <Session> session = FindSession (handle);

		if (!session)
		{
			ThrowVcException (env, kErrorNotFound, "the volume handle is not valid");
			return std::shared_ptr <Session> ();
		}

		return session;
	}

	const char *VolumeTypeName (VeraCrypt::VolumeType::Enum type)
	{
		switch (type)
		{
		case VeraCrypt::VolumeType::Normal: return "normal";
		case VeraCrypt::VolumeType::Hidden: return "hidden";
		default: return "unknown";
		}
	}

	const char *ProtectionName (VeraCrypt::VolumeProtection::Enum protection)
	{
		switch (protection)
		{
		case VeraCrypt::VolumeProtection::ReadOnly: return "readOnly";
		case VeraCrypt::VolumeProtection::HiddenVolumeReadOnly: return "hiddenVolumeReadOnly";
		default: return "none";
		}
	}

	std::string BoolJson (bool value)
	{
		return value ? "true" : "false";
	}
}

extern "C"
{
	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeInit (JNIEnv *env, jclass)
	{
		try
		{
			VeraCrypt::InitAndroidCore ();
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeSelfTest (JNIEnv *env, jclass)
	{
		try
		{
			VeraCrypt::InitAndroidCore ();
			VeraCrypt::EncryptionTest::TestAll ();
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeGetVersion (JNIEnv *env, jclass)
	{
		try
		{
			std::string version = VeraCrypt::Version::String ();
			return env->NewStringUTF (version.c_str ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeGetAccelerationInfo (JNIEnv *env, jclass)
	{
		try
		{
			VeraCrypt::InitAndroidCore ();
			return env->NewStringUTF (VeraCrypt::GetAccelerationInfo ().c_str ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeSetParallelKeyDerivation (JNIEnv *env, jclass, jboolean enabled)
	{
		try
		{
			VeraCrypt::SetParallelKeyDerivation (enabled);
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeSetVolumeReadOnly (JNIEnv *env, jclass, jboolean readOnly)
	{
		vcandroid::SetVolumeReadOnly (readOnly);
	}

	JNIEXPORT jboolean JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeIsRootAvailable (JNIEnv *env, jclass)
	{
		return vcandroid::IsRootAvailable ();
	}

	// Returns a JSON object describing the mount, which the Kotlin side keeps
	// around because unmounting needs the loop device and the dm name again.
	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeRootMount (JNIEnv *env, jclass,
		jstring sourcePath, jboolean isBlockDevice, jbyteArray password, jint pim, jstring mountPoint,
		jstring helperPath)
	{
		try
		{
			vcandroid::RootMountInfo info = vcandroid::RootMount (
				vcandroid::ToStdString (env, sourcePath),
				isBlockDevice,
				vcandroid::ToByteVector (env, password),
				pim,
				vcandroid::ToStdString (env, mountPoint),
				vcandroid::ToStdString (env, helperPath));

			std::string json = "{";
			json += "\"loopDevice\":\"" + vcandroid::JsonEscape (info.loopDevice) + "\",";
			json += "\"dmName\":\"" + vcandroid::JsonEscape (info.dmName) + "\",";
			json += "\"dmPath\":\"" + vcandroid::JsonEscape (info.dmPath) + "\",";
			json += "\"mountPoint\":\"" + vcandroid::JsonEscape (info.mountPoint) + "\",";
			json += "\"filesystemType\":\"" + vcandroid::JsonEscape (info.filesystemType) + "\"";
			json += "}";

			return env->NewStringUTF (json.c_str ());
		}
		catch (const vcandroid::NtfsKernelDriverUnavailable &e)
		{
			vcandroid::ThrowVcException (env, vcandroid::kErrorNtfsDriverUnavailable, e.what ());
			return nullptr;
		}
		catch (...)
		{
			vcandroid::ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeRootUnmount (JNIEnv *env, jclass,
		jstring loopDevice, jstring dmName, jstring mountPoint)	{
		try
		{
			vcandroid::RootMountInfo info;
			info.loopDevice = vcandroid::ToStdString (env, loopDevice);
			info.dmName = vcandroid::ToStdString (env, dmName);
			info.mountPoint = vcandroid::ToStdString (env, mountPoint);
			info.mounted = true;

			vcandroid::RootUnmount (info);
		}
		catch (...)
		{
			vcandroid::ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeBindUsbStorage (JNIEnv *env, jclass,
		jstring usbInterface)
	{
		try
		{
			std::string disk = vcandroid::BindUsbStorage (
				vcandroid::ToStdString (env, usbInterface));

			return env->NewStringUTF (disk.c_str ());
		}
		catch (...)
		{
			vcandroid::ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeUnbindUsbStorage (JNIEnv *env, jclass,
		jstring usbInterface)
	{
		try
		{
			vcandroid::UnbindUsbStorage (vcandroid::ToStdString (env, usbInterface));
		}
		catch (...)
		{
			vcandroid::ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFindEncryptedPartition (JNIEnv *env, jclass,
		jstring disk)
	{
		try
		{
			std::string partition = vcandroid::FindEncryptedPartition (
				vcandroid::ToStdString (env, disk));

			return env->NewStringUTF (partition.c_str ());
		}
		catch (...)
		{
			vcandroid::ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeCleanupStaleRootMounts (JNIEnv *env, jclass)
	{
		try
		{
			vcandroid::CleanupStaleRootMounts ();
		}
		catch (...)
		{
			vcandroid::ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeStartMountWatchdog (JNIEnv *env, jclass,
		jint appPid, jstring scriptPath)
	{
		try
		{
			vcandroid::StartMountWatchdog (appPid,
				vcandroid::ToStdString (env, scriptPath));
		}
		catch (...)
		{
			vcandroid::ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFindUsbStorageInterface (JNIEnv *env, jclass,
		jint vendorId, jint productId)
	{
		try
		{
			std::string interfaceName = vcandroid::FindUsbStorageInterface (
				static_cast <uint16_t> (vendorId),
				static_cast <uint16_t> (productId));

			return env->NewStringUTF (interfaceName.c_str ());
		}
		catch (...)
		{
			vcandroid::ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeSetSha512Hardware (JNIEnv *env, jclass, jboolean enabled)
	{
		try
		{
			VeraCrypt::SetSha512HardwareEnabled (enabled);
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeGetAvailableCiphers (JNIEnv *env, jclass)
	{
		try
		{
			VeraCrypt::EncryptionAlgorithmList algorithms = VeraCrypt::EncryptionAlgorithm::GetAvailableAlgorithms ();

			std::ostringstream json;
			json << "[";

			bool first = true;

			for (VeraCrypt::EncryptionAlgorithmList::iterator it = algorithms.begin (); it != algorithms.end (); ++it)
			{
				std::shared_ptr <VeraCrypt::EncryptionAlgorithm> algorithm = *it;

				if (!first)
					json << ",";

				first = false;

				json << "{\"name\":\"" << JsonEscape (WideToUtf8 (algorithm->GetName ())) << "\""
					<< ",\"deprecated\":" << BoolJson (algorithm->IsDeprecated ())
					<< ",\"keySize\":" << algorithm->GetKeySize ()
					<< "}";
			}

			json << "]";

			return env->NewStringUTF (json.str ().c_str ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeGetAvailableHashes (JNIEnv *env, jclass)
	{
		try
		{
			VeraCrypt::Pkcs5KdfList algorithms = VeraCrypt::Pkcs5Kdf::GetAvailableAlgorithms ();

			std::ostringstream json;
			json << "[";

			bool first = true;

			for (VeraCrypt::Pkcs5KdfList::iterator it = algorithms.begin (); it != algorithms.end (); ++it)
			{
				std::shared_ptr <VeraCrypt::Pkcs5Kdf> kdf = *it;

				if (!first)
					json << ",";

				first = false;

				json << "{\"name\":\"" << JsonEscape (WideToUtf8 (kdf->GetName ())) << "\""
					<< ",\"deprecated\":" << BoolJson (kdf->IsDeprecated ())
					<< ",\"argon2\":" << BoolJson (kdf->IsArgon2 ())
					<< ",\"defaultPim\":" << kdf->GetDefaultPim ()
					<< "}";
			}

			json << "]";

			return env->NewStringUTF (json.str ().c_str ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeChangePassword (
		JNIEnv *env, jclass, jlong handle, jbyteArray replacement, jint pim)
	{
		try
		{
			auto session = RequireSession (env, handle);
			if (!session)
				return;
			std::lock_guard <std::mutex> lock (session->ioMutex);
			auto volume = session->volume;
			if (!volume || volume->GetType () != VeraCrypt::VolumeType::Normal
				|| !volume->GetLayout ()->HasBackupHeader () || IsVolumeReadOnly ())
				throw fat::Error ("Password changes require a writable standard container with a backup header");

			const auto length = env->GetArrayLength (replacement);
			if (length <= 0 || length > 128 || pim < 0)
				throw VeraCrypt::ParameterIncorrect (SRC_POS);
			VeraCrypt::SecureBuffer bytes (length);
			env->GetByteArrayRegion (replacement, 0, length, reinterpret_cast<jbyte *> (bytes.Ptr ()));
			if (env->ExceptionCheck ())
				return;
			auto password = std::make_shared<VeraCrypt::VolumePassword> (bytes.Ptr (), length);
			// This is a temporary copy. Only the final pass for each header is needed.
			VeraCrypt::Core->ChangePassword (volume, password, pim, {}, false, {}, 1);
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jlong JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeOpenVolume (
		JNIEnv *env, jclass, jstring jpath, jbyteArray jpassword, jint pim,
		jobjectArray jkeyfiles, jboolean useBackupHeader)
	{
		try
		{
			auto start = std::chrono::steady_clock::now ();

			VeraCrypt::InitAndroidCore ();

			std::string path = ToStdString (env, jpath);
			std::vector <uint8_t> passwordBytes = ToByteVector (env, jpassword);
			std::vector <std::string> keyfilePaths = ToStringVector (env, jkeyfiles);

			std::shared_ptr <VeraCrypt::VolumePassword> password = MakePassword (passwordBytes);
			std::shared_ptr <VeraCrypt::KeyfileList> keyfiles = MakeKeyfiles (keyfilePaths);

			std::shared_ptr <VeraCrypt::Volume> volume (new VeraCrypt::Volume ());

			volume->Open (
				VeraCrypt::VolumePath (Utf8ToWide (path)),
				false,                      // preserveTimestamps
				password,
				pim,
				std::shared_ptr <VeraCrypt::Pkcs5Kdf> (),   // try every supported KDF
				keyfiles,
				false,                      // emvSupportEnabled
				VeraCrypt::VolumeProtection::None,
				std::shared_ptr <VeraCrypt::VolumePassword> (),
				0,
				std::shared_ptr <VeraCrypt::Pkcs5Kdf> (),
				std::shared_ptr <VeraCrypt::KeyfileList> (),
				false,                      // sharedAccessAllowed
				VeraCrypt::VolumeType::Unknown,
				useBackupHeader,
				false);                     // partitionInSystemEncryptionScope

			std::shared_ptr <Session> session (new Session ());
			session->volume = volume;
			session->path = path;
			session->device = CreateVolumeBlockDevice (volume);
			session->sectorSize = (uint32_t) volume->GetSectorSize ();
			session->dataSize = volume->GetSize ();

			jlong handle = RegisterSession (session);

			auto elapsed = std::chrono::duration_cast <std::chrono::milliseconds> (
				std::chrono::steady_clock::now () - start).count ();

			VeraCrypt::LogTiming ("open", (long long) elapsed,
				WideToUtf8 (volume->GetEncryptionAlgorithm ()->GetName ()),
				WideToUtf8 (volume->GetPkcs5Kdf ()->GetName ()));

			return handle;
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return 0;
		}
	}

	JNIEXPORT jlong JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeOpenRawFileVolume (
		JNIEnv *env, jclass, jstring jpath, jbyteArray jpassword, jint pim, jboolean useBackupHeader)
	{
		try
		{
			auto start = std::chrono::steady_clock::now ();

			VeraCrypt::InitAndroidCore ();

			std::string path = ToStdString (env, jpath);
			std::vector <uint8_t> passwordBytes = ToByteVector (env, jpassword);

			std::shared_ptr <RawBlockDevice> rawDevice (new FileRawBlockDevice (path));

			std::shared_ptr <RawVolume> rawVolume = RawVolume::Open (
				rawDevice, passwordBytes, pim, useBackupHeader);

			std::shared_ptr <Session> session (new Session ());
			session->rawVolume = rawVolume;
			session->path = path;
			session->device = std::shared_ptr <fat::BlockDevice> (
				new EncryptedVolumeBlockDevice (rawVolume));
			session->sectorSize = rawVolume->SectorSize ();
			session->dataSize = rawVolume->DataSize ();

			jlong handle = RegisterSession (session);

			auto elapsed = std::chrono::duration_cast <std::chrono::milliseconds> (
				std::chrono::steady_clock::now () - start).count ();

			VeraCrypt::LogTiming ("open-raw", (long long) elapsed,
				rawVolume->Info ().cipher, rawVolume->Info ().kdf);

			return handle;
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return 0;
		}
	}

	JNIEXPORT jlong JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeOpenFdVolume (
		JNIEnv *env, jclass, jint fd, jlong sizeHint, jbyteArray jpassword, jint pim, jboolean useBackupHeader)
	{
		try
		{
			auto start = std::chrono::steady_clock::now ();
			VeraCrypt::InitAndroidCore ();

			std::vector <uint8_t> passwordBytes = ToByteVector (env, jpassword);
			std::shared_ptr <RawBlockDevice> rawDevice (
				new DescriptorRawBlockDevice (fd, sizeHint > 0 ? (uint64_t) sizeHint : 0));
			std::shared_ptr <RawVolume> rawVolume = RawVolume::Open (
				rawDevice, passwordBytes, pim, useBackupHeader);

			std::shared_ptr <Session> session (new Session ());
			session->rawVolume = rawVolume;
			session->path = "saf";
			session->device = std::shared_ptr <fat::BlockDevice> (
				new EncryptedVolumeBlockDevice (rawVolume));
			session->sectorSize = rawVolume->SectorSize ();
			session->dataSize = rawVolume->DataSize ();

			jlong handle = RegisterSession (session);
			auto elapsed = std::chrono::duration_cast <std::chrono::milliseconds> (
				std::chrono::steady_clock::now () - start).count ();
			VeraCrypt::LogTiming ("open-saf", (long long) elapsed,
				rawVolume->Info ().cipher, rawVolume->Info ().kdf);
			return handle;
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return 0;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeCloseVolume (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <Session> session = FindSession (handle);

			if (!session)
				return;

			std::lock_guard <std::mutex> lock (session->ioMutex);

			if (session->fs)
			{
				try
				{
					session->fs->Flush ();
				}
				catch (...)
				{
					// The volume is going away anyway.
				}

				session->fs.reset ();
			}

			session->device.reset ();
			session->rawVolume.reset ();

			if (session->volume)
			{
				session->volume->Close ();
				session->volume.reset ();
			}

			RemoveSession (handle);
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeGetVolumeInfo (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <Session> session = RequireSession (env, handle);

			if (!session)
				return nullptr;

			std::lock_guard <std::mutex> lock (session->ioMutex);

			std::string cipher;
			std::string kdf;
			std::string type;
			std::string version;
			uint64_t size = 0;
			uint64_t hostSize = 0;
			uint64_t encryptedSize = 0;
			uint32_t sectorSize = session->sectorSize;
			int pim = 0;
			uint64_t headerCreationTime = 0;
			uint64_t volumeCreationTime = 0;
			bool masterKeyVulnerable = false;

			if (session->volume)
			{
				std::shared_ptr <VeraCrypt::Volume> volume = session->volume;

				cipher = WideToUtf8 (volume->GetEncryptionAlgorithm ()->GetName ());
				kdf = WideToUtf8 (volume->GetPkcs5Kdf ()->GetName ());
				type = VolumeTypeName (volume->GetType ());
				version = VeraCrypt::Version::String ();
				size = volume->GetSize ();
				hostSize = volume->GetHostSize ();
				encryptedSize = volume->GetEncryptedSize ();
				pim = volume->GetPim ();
				headerCreationTime = volume->GetHeaderCreationTime ();
				volumeCreationTime = volume->GetVolumeCreationTime ();
				masterKeyVulnerable = volume->IsMasterKeyVulnerable ();
			}
			else if (session->rawVolume)
			{
				const RawVolumeInfo &info = session->rawVolume->Info ();

				cipher = info.cipher;
				kdf = info.kdf;
				type = info.type;
				version = info.version;
				size = info.dataSize;
				hostSize = info.hostSize;
				encryptedSize = info.encryptedAreaLength;
				pim = info.pim;
				headerCreationTime = info.headerCreationTime;
				volumeCreationTime = info.volumeCreationTime;
				masterKeyVulnerable = info.masterKeyVulnerable;
			}
			else
			{
				ThrowVcException (env, kErrorGeneric, "the session has no volume");
				return nullptr;
			}

			std::ostringstream json;

			json << "{"
				<< "\"path\":\"" << JsonEscape (session->path) << "\""
				<< ",\"size\":" << size
				<< ",\"hostSize\":" << hostSize
				<< ",\"encryptedSize\":" << encryptedSize
				<< ",\"sectorSize\":" << sectorSize
				<< ",\"type\":\"" << type << "\""
				<< ",\"cipher\":\"" << JsonEscape (cipher) << "\""
				<< ",\"kdf\":\"" << JsonEscape (kdf) << "\""
				<< ",\"pim\":" << pim
				<< ",\"headerCreationTime\":" << headerCreationTime
				<< ",\"volumeCreationTime\":" << volumeCreationTime
				<< ",\"masterKeyVulnerable\":" << BoolJson (masterKeyVulnerable)
				<< ",\"protection\":\"none\""
				<< ",\"version\":\"" << JsonEscape (version) << "\""
				<< "}";

			return env->NewStringUTF (json.str ().c_str ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT jbyteArray JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeReadData (
		JNIEnv *env, jclass, jlong handle, jlong offset, jint length)
	{
		try
		{
			std::shared_ptr <Session> session = RequireSession (env, handle);

			if (!session)
				return nullptr;

			std::lock_guard <std::mutex> lock (session->ioMutex);

			if (length <= 0)
				throw VeraCrypt::ParameterIncorrect (SRC_POS);

			uint64_t sectorSize = session->sectorSize;

			if ((uint64_t) length % sectorSize != 0 || (uint64_t) offset % sectorSize != 0)
				throw VeraCrypt::ParameterIncorrect (SRC_POS);

			if ((uint64_t) offset + (uint64_t) length > session->dataSize)
				throw VeraCrypt::ParameterIncorrect (SRC_POS);

			std::vector <uint8_t> buffer ((size_t) length);
			session->device->Read ((uint64_t) offset, buffer.data (), buffer.size ());

			return ToByteArray (env, buffer.data (), buffer.size ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeWriteData (
		JNIEnv *env, jclass, jlong handle, jlong offset, jbyteArray jdata)
	{
		try
		{
			std::shared_ptr <Session> session = RequireSession (env, handle);

			if (!session)
				return;

			std::vector <uint8_t> data = ToByteVector (env, jdata);

			std::lock_guard <std::mutex> lock (session->ioMutex);

			if (data.empty ())
				return;

			uint64_t sectorSize = session->sectorSize;

			if (data.size () % sectorSize != 0 || (uint64_t) offset % sectorSize != 0)
				throw VeraCrypt::ParameterIncorrect (SRC_POS);

			if ((uint64_t) offset + data.size () > session->dataSize)
				throw VeraCrypt::ParameterIncorrect (SRC_POS);

			session->device->Write ((uint64_t) offset, data.data (), data.size ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeFlushVolume (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <Session> session = RequireSession (env, handle);

			if (!session)
				return;

			std::lock_guard <std::mutex> lock (session->ioMutex);

			if (session->fs)
				session->fs->Flush ();

			if (session->exfatFs)
				session->exfatFs->Flush ();

			if (session->volume)
				session->volume->GetFile ()->Flush ();
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT jlong JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeCreateVolume (
		JNIEnv *env, jclass, jstring jpath, jlong sizeBytes, jbyteArray jpassword, jint pim,
		jstring jcipher, jstring jhash, jboolean quick)
	{
		try
		{
			VeraCrypt::InitAndroidCore ();

			std::string path = ToStdString (env, jpath);
			std::vector <uint8_t> passwordBytes = ToByteVector (env, jpassword);
			std::string cipherName = ToStdString (env, jcipher);
			std::string hashName = ToStdString (env, jhash);

			std::shared_ptr <VeraCrypt::VolumeCreationOptions> options (
				new VeraCrypt::VolumeCreationOptions ());

			options->Path = VeraCrypt::VolumePath (Utf8ToWide (path));
			options->Type = VeraCrypt::VolumeType::Normal;
			options->Size = (uint64_t) sizeBytes;
			options->Password = MakePassword (passwordBytes);
			options->Pim = pim;
			options->Keyfiles = std::shared_ptr <VeraCrypt::KeyfileList> ();
			options->VolumeHeaderKdf = SelectKdf (hashName);
			options->EA = SelectCipher (cipherName);
			options->Quick = quick;
			options->EMVSupportEnabled = false;
			options->Filesystem = VeraCrypt::VolumeCreationOptions::FilesystemType::FAT;
			options->FilesystemClusterSize = 0;
			options->SectorSize = 0;

			std::shared_ptr <CreationTask> task (new CreationTask ());
			task->creator = std::shared_ptr <VeraCrypt::VolumeCreator> (new VeraCrypt::VolumeCreator ());
			task->options = options;

			task->thread = std::thread ([task] ()
			{
				int errorCode = 0;
				std::string errorMessage;

				try
				{
					task->creator->CreateVolume (task->options);

					// VolumeCreator starts its own worker thread; wait for it.
					while (task->creator->GetProgressInfo ().CreationInProgress)
						std::this_thread::sleep_for (std::chrono::milliseconds (50));

					VeraCrypt::VolumeCreator::ProgressInfo info = task->creator->GetProgressInfo ();

					if (info.Stage == VeraCrypt::VolumeCreator::ProgressStage::Aborted)
					{
						errorCode = kErrorAborted;
						errorMessage = "volume creation was aborted";
					}
					else
					{
						task->creator->CheckResult ();
					}
				}
				catch (VeraCrypt::PasswordException &e)
				{
					errorCode = kErrorWrongPassword;
					errorMessage = e.what ();
				}
				catch (VeraCrypt::ParameterIncorrect &e)
				{
					errorCode = kErrorInvalidArgument;
					errorMessage = e.what ();
				}
				catch (VeraCrypt::SystemException &e)
				{
					errorCode = kErrorIo;
					errorMessage = e.what ();
				}
				catch (VeraCrypt::Exception &e)
				{
					errorCode = kErrorGeneric;
					errorMessage = e.what ();
				}
				catch (std::exception &e)
				{
					errorCode = kErrorGeneric;
					errorMessage = e.what ();
				}
				catch (...)
				{
					errorCode = kErrorGeneric;
					errorMessage = "unknown native error";
				}

				std::lock_guard <std::mutex> lock (task->mutex);
				task->errorCode = errorCode;
				task->errorMessage = errorMessage;
				task->finished = true;
			});

			return RegisterCreationTask (task);
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return 0;
		}
	}

	JNIEXPORT jstring JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeCreateProgress (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <CreationTask> task = FindCreationTask (handle);

			if (!task)
				throw VeraCrypt::ParameterIncorrect (SRC_POS);

			VeraCrypt::VolumeCreator::ProgressInfo info = task->creator->GetProgressInfo ();

			bool finished;
			int errorCode;
			std::string errorMessage;

			{
				std::lock_guard <std::mutex> lock (task->mutex);
				finished = task->finished;
				errorCode = task->errorCode;
				errorMessage = task->errorMessage;
			}

			uint64_t percent = info.TotalSize != 0
				? (uint64_t) ((double) info.SizeDone * 100.0 / (double) info.TotalSize)
				: 0;

			if (percent > 100)
				percent = 100;

			std::ostringstream json;

			json << "{"
				<< "\"finished\":" << BoolJson (finished)
				<< ",\"stage\":" << (int) info.Stage
				<< ",\"percent\":" << percent
				<< ",\"sizeDone\":" << info.SizeDone
				<< ",\"totalSize\":" << info.TotalSize
				<< ",\"errorCode\":" << errorCode
				<< ",\"errorMessage\":\"" << JsonEscape (errorMessage) << "\""
				<< "}";

			return env->NewStringUTF (json.str ().c_str ());
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
			return nullptr;
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeCreateWait (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <CreationTask> task = FindCreationTask (handle);

			if (!task)
				throw VeraCrypt::ParameterIncorrect (SRC_POS);

			if (task->thread.joinable ())
				task->thread.join ();

			int errorCode;
			std::string errorMessage;

			{
				std::lock_guard <std::mutex> lock (task->mutex);
				errorCode = task->errorCode;
				errorMessage = task->errorMessage;
			}

			if (errorCode != 0)
				ThrowVcException (env, errorCode, errorMessage);
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeCreateAbort (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <CreationTask> task = FindCreationTask (handle);

			if (task)
				task->creator->Abort ();
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}

	JNIEXPORT void JNICALL Java_io_github_make_1the_1snow_1fall_snowvault_vc_VeraCryptNative_nativeCreateRelease (JNIEnv *env, jclass, jlong handle)
	{
		try
		{
			std::shared_ptr <CreationTask> task = FindCreationTask (handle);

			if (!task)
				return;

			if (task->thread.joinable ())
				task->thread.join ();

			RemoveCreationTask (handle);
		}
		catch (...)
		{
			ThrowFromCurrentException (env);
		}
	}
}
