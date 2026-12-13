#include "vc_android_core.h"

#include "Core/Core.h"
#include "Core/RandomNumberGenerator.h"
#include "Crypto/cpu.h"
#include "Volume/EncryptionThreadPool.h"

#include <android/log.h>
#include <sys/auxv.h>

#include <chrono>
#include <cstring>
#include <mutex>
#include <sstream>

// bionic does not define these; the values come from the kernel's auxv layout.
#ifndef AT_HWCAP2
#define AT_HWCAP2 26
#endif

#ifndef HWCAP2_SHA512
#define HWCAP2_SHA512 (1 << 13)
#endif

namespace VeraCrypt
{
	unique_ptr <CoreBase> Core;
	unique_ptr <CoreBase> CoreDirect;

	// Drops the transform cached by the first sha512_begin, so a runtime change
	// of the hardware flag takes effect on the next key derivation.
	extern "C" void sha512_reset_transform (void);

	// Set when the CPU advertises SHA-512 instructions but the implementation
	// failed its self test, so the hardware path had to be turned off.
	static bool Sha512SelfTestFailed = false;

#if defined(VC_ARMV8_SHA512_INTRINSICS)
	extern "C" void sha512_compress_digest_armv82 (const void *input_data, uint64 digest[8], uint64 num_blks);

	namespace
	{
		const uint64 Sha512Iv[8] = {
			0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
			0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
			0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
			0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
		};

		void LogSha512Mismatch (const char *name, const uint64 *got, const uint64 *expected)
		{
			__android_log_print (ANDROID_LOG_ERROR, "VeraCrypt",
				"SHA-512 self-test FAILED for '%s'\n"
				"  got      %016llx %016llx %016llx %016llx\n"
				"           %016llx %016llx %016llx %016llx\n"
				"  expected %016llx %016llx %016llx %016llx\n"
				"           %016llx %016llx %016llx %016llx",
				name,
				(unsigned long long) got[0], (unsigned long long) got[1],
				(unsigned long long) got[2], (unsigned long long) got[3],
				(unsigned long long) got[4], (unsigned long long) got[5],
				(unsigned long long) got[6], (unsigned long long) got[7],
				(unsigned long long) expected[0], (unsigned long long) expected[1],
				(unsigned long long) expected[2], (unsigned long long) expected[3],
				(unsigned long long) expected[4], (unsigned long long) expected[5],
				(unsigned long long) expected[6], (unsigned long long) expected[7]);
		}

		// Compresses one padded block starting from the SHA-512 IV and compares
		// the result against a known digest. The whole 80 rounds are exercised,
		// so a wrong instruction sequence is caught here.
		bool CheckSha512Vector (const char *name, const uint8 *block, const uint64 *expected)
		{
			uint64 state[8];
			memcpy (state, Sha512Iv, sizeof (Sha512Iv));

			sha512_compress_digest_armv82 (block, state, 1);

			if (memcmp (state, expected, sizeof (Sha512Iv)) == 0)
				return true;

			LogSha512Mismatch (name, state, expected);
			return false;
		}

		// The ARMv8.2 SHA-512 compression function is only trusted after it
		// reproduces known vectors. A mismatch disables the hardware path for
		// the rest of the process, so a broken implementation degrades to
		// "slower key derivation" instead of "wrong key derivation", which
		// would make every volume unopenable.
		bool VerifySha512Hardware ()
		{
			if (!g_hasSHA512ARM)
				return true;

			uint8 block[128];

			// Vector 1: the empty message.
			memset (block, 0, sizeof (block));
			block[0] = 0x80;

			static const uint64 emptyDigest[8] = {
				0xcf83e1357eefb8bdULL, 0xf1542850d66d8007ULL,
				0xd620e4050b5715dcULL, 0x83f4a921d36ce9ceULL,
				0x47d0d13c5d85f2b0ULL, 0xff8318d2877eec2fULL,
				0x63b931bd47417a81ULL, 0xa538327af927da3eULL
			};

			if (!CheckSha512Vector ("empty", block, emptyDigest))
				return false;

			// Vector 2: "abc", which exercises a non-zero length field.
			memset (block, 0, sizeof (block));
			block[0] = 'a';
			block[1] = 'b';
			block[2] = 'c';
			block[3] = 0x80;
			block[127] = 24;   // message length in bits, big endian

			static const uint64 abcDigest[8] = {
				0xddaf35a193617abaULL, 0xcc417349ae204131ULL,
				0x12e6fa4e89a97ea2ULL, 0x0a9eeee64b55d39aULL,
				0x2192992a274fc1a8ULL, 0x36ba3c23a3feebbdULL,
				0x454d4423643ce80eULL, 0x2a9ac94fa54ca49fULL
			};

			return CheckSha512Vector ("abc", block, abcDigest);
		}
	}
#endif

	// --- stubs for the Linux "requester" helper --------------------------------
	//
	// Platform/Unix/File.cpp falls back to opening a file through a privileged
	// helper process when it gets EACCES. That helper lives in
	// Platform/Unix/RequesterAccess.cpp, which talks to a desktop daemon over a
	// unix socket; it is not compiled here. Android apps cannot gain root this
	// way, so both entry points simply report failure.

	bool File::OpenAsRequester (const FilePath &, int)
	{
		return false;
	}

	void File::RestoreTimestampsAsRequester () const
	{
	}

	// --- mount / device related entry points: not available on Android -------

	void AndroidCore::CheckFilesystem (shared_ptr <VolumeInfo>, bool) const
	{
		throw NotApplicable (SRC_POS);
	}

	void AndroidCore::DismountFilesystem (const DirectoryPath &, bool) const
	{
		throw NotApplicable (SRC_POS);
	}

	shared_ptr <VolumeInfo> AndroidCore::DismountVolume (shared_ptr <VolumeInfo>, bool, bool)
	{
		throw NotApplicable (SRC_POS);
	}

	bool AndroidCore::FilesystemSupportsLargeFiles (const FilePath &) const
	{
		// Only used by the mount path; containers always use FAT32 or larger.
		return true;
	}

	DirectoryPath AndroidCore::GetDeviceMountPoint (const DevicePath &) const
	{
		throw NotApplicable (SRC_POS);
	}

	uint32 AndroidCore::GetDeviceSectorSize (const DevicePath &) const
	{
		throw NotApplicable (SRC_POS);
	}

	uint64 AndroidCore::GetDeviceSize (const DevicePath &) const
	{
		throw NotApplicable (SRC_POS);
	}

	HostDeviceList AndroidCore::GetHostDevices (bool) const
	{
		return HostDeviceList();
	}

	int AndroidCore::GetOSMajorVersion () const
	{
		return 0;
	}

	int AndroidCore::GetOSMinorVersion () const
	{
		return 0;
	}

	VolumeInfoList AndroidCore::GetMountedVolumes (const VolumePath &) const
	{
		// Nothing is ever mounted by this core; containers are opened on demand.
		return VolumeInfoList();
	}

	bool AndroidCore::HasAdminPrivileges () const
	{
		// Reported as true so that VolumeCreator does not try to take ownership
		// of block devices, which cannot happen for file-hosted containers.
		return true;
	}

	bool AndroidCore::IsDevicePresent (const DevicePath &) const
	{
		return false;
	}

	bool AndroidCore::IsInPortableMode () const
	{
		return true;
	}

	bool AndroidCore::IsMountPointAvailable (const DirectoryPath &) const
	{
		throw NotApplicable (SRC_POS);
	}

	bool AndroidCore::IsOSVersion (int, int) const
	{
		return false;
	}

	bool AndroidCore::IsOSVersionLower (int, int) const
	{
		return false;
	}

	bool AndroidCore::IsPasswordCacheEmpty () const
	{
		return true;
	}

	VolumeSlotNumber AndroidCore::MountPointToSlotNumber (const DirectoryPath &) const
	{
		throw NotApplicable (SRC_POS);
	}

	shared_ptr <VolumeInfo> AndroidCore::MountVolume (MountOptions &)
	{
		throw NotApplicable (SRC_POS);
	}

	void AndroidCore::SetFileOwner (const FilesystemPath &, const UserId &) const
	{
		// Containers live in the app sandbox or in shared storage; ownership is
		// whatever the platform gave us, so this is intentionally a no-op.
	}

	DirectoryPath AndroidCore::SlotNumberToMountPoint (VolumeSlotNumber) const
	{
		throw NotApplicable (SRC_POS);
	}

	void AndroidCore::WipePasswordCache () const
	{
		// No password cache is used.
	}

	bool AndroidCore::IsProtectedSystemDirectory (const DirectoryPath &) const
	{
		return false;
	}

	bool AndroidCore::IsDirectoryOnUserPath (const DirectoryPath &) const
	{
		return false;
	}

	void InitAndroidCore ()
	{
		static std::once_flag initFlag;

		std::call_once (initFlag, [] ()
		{
#if defined(VC_VERACRYPT_DIAGNOSTICS)
			auto start = std::chrono::steady_clock::now ();
#endif
			// Probe the CPU once so that the ARMv8 AES/SHA-256 paths can be
			// selected at runtime. Upstream does this from the desktop UI code.
#if CRYPTOPP_BOOL_ARMV8
			DetectArmFeatures ();
#endif

#if defined(VC_ARMV8_SHA512_INTRINSICS)
			if (!VerifySha512Hardware ())
			{
				g_hasSHA512ARM = 0;
				Sha512SelfTestFailed = true;
			}
#endif

#if CRYPTOPP_BOOL_ARMV8
			__android_log_print (ANDROID_LOG_INFO, "VeraCrypt",
				"hardware crypto: AES=%d SHA-256=%d SHA-512=%d (self-test failed: %d)",
				(int) g_hasAESARM, (int) g_hasSHA256ARM, (int) g_hasSHA512ARM,
				(int) Sha512SelfTestFailed);
#else
			__android_log_print (ANDROID_LOG_INFO, "VeraCrypt",
				"hardware crypto: none (target is not ARMv8)");
#endif

			Core.reset (new AndroidCore ());
			CoreDirect.reset (new AndroidCore ());

			RandomNumberGenerator::Start();

#if defined(VC_VERACRYPT_DIAGNOSTICS)
			auto elapsed = std::chrono::duration_cast <std::chrono::milliseconds> (
				std::chrono::steady_clock::now () - start).count ();

			__android_log_print (ANDROID_LOG_INFO, "VeraCrypt", "init: %lld ms",
				(long long) elapsed);
#endif
		});
	}

	std::string GetAccelerationInfo ()
	{
		std::ostringstream json;

#if CRYPTOPP_BOOL_ARMV8
		json << "{\"aes\":" << (g_hasAESARM ? "true" : "false")
			<< ",\"sha256\":" << (g_hasSHA256ARM ? "true" : "false")
			<< ",\"sha512\":" << (g_hasSHA512ARM ? "true" : "false")
			<< ",\"sha512SelfTestFailed\":" << (Sha512SelfTestFailed ? "true" : "false")
			<< "}";
#else
		json << "{\"aes\":false,\"sha256\":false,\"sha512\":false,\"sha512SelfTestFailed\":false}";
#endif

		return json.str ();
	}

	bool IsSha512HardwareEnabled ()
	{
#if CRYPTOPP_BOOL_ARMV8
		return g_hasSHA512ARM != 0;
#else
		return false;
#endif
	}

	void LogTiming (const char *label, long long milliseconds,
		const std::string &cipher, const std::string &kdf)
	{
#if defined(VC_VERACRYPT_DIAGNOSTICS)
		__android_log_print (ANDROID_LOG_INFO, "VeraCrypt",
			"%s: %lld ms (cipher=%s, kdf=%s, sha512Hw=%d)",
			label, milliseconds, cipher.c_str (), kdf.c_str (),
			(int) IsSha512HardwareEnabled ());
#else
		// Release build: nothing to report. The callers' clock reads are
		// optimised away because this function has no side effects.
		(void) label;
		(void) milliseconds;
		(void) cipher;
		(void) kdf;
#endif
	}

	void SetParallelKeyDerivation (bool enabled)
	{
		if (enabled)
		{
			if (!EncryptionThreadPool::IsRunning ())
				EncryptionThreadPool::Start ();
		}
		else if (EncryptionThreadPool::IsRunning ())
		{
			EncryptionThreadPool::Stop ();
		}
	}

	bool IsParallelKeyDerivationEnabled ()
	{
		return EncryptionThreadPool::IsRunning ();
	}

	void SetSha512HardwareEnabled (bool enabled)
	{
		// The transform is picked once per process and then cached, so the
		// cached choice has to be dropped or the new setting would not apply
		// until the next start.
		sha512_reset_transform ();

#if CRYPTOPP_BOOL_ARMV8
		if (enabled)
		{
			g_hasSHA512ARM = (getauxval (AT_HWCAP2) & HWCAP2_SHA512) != 0;

			// Re-run the self test: the flag may have been cleared by a previous
			// failure, and a device that passed once can be trusted again.
			if (g_hasSHA512ARM && !VerifySha512Hardware ())
			{
				g_hasSHA512ARM = 0;
				Sha512SelfTestFailed = true;
			}
			else
			{
				Sha512SelfTestFailed = false;
			}
		}
		else
		{
			g_hasSHA512ARM = 0;
			Sha512SelfTestFailed = false;
		}
#else
		// Nothing to switch on a target that has no ARMv8 crypto extension.
		(void) enabled;
#endif
	}
}
