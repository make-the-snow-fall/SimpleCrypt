/*
 Android adaptation of the VeraCrypt core.

 The upstream Unix build instantiates CoreUnix/CoreLinux, which mount volumes
 through FUSE, loop devices and device-mapper. None of that is available on
 Android, so this file provides a CoreBase implementation that only supports
 what a file-hosted container needs: opening volumes, creating volumes and
 formatting them.

 The globals VeraCrypt::Core and VeraCrypt::CoreDirect are defined here as
 well; upstream defines them in Core/Unix/CoreUnix.cpp, which is not compiled.
*/

#ifndef VC_ANDROID_CORE_H
#define VC_ANDROID_CORE_H

#include "Core/CoreBase.h"

namespace VeraCrypt
{
	// Minimal CoreBase implementation for Android. Every mount/device related
	// entry point throws NotApplicable; the container operations inherited from
	// CoreBase (OpenVolume, ChangePassword, RandomizeEncryptionAlgorithmKey,
	// ReEncryptVolumeHeaderWithNewSalt) work unchanged.
	class AndroidCore : public CoreBase
	{
	public:
		AndroidCore () { }
		virtual ~AndroidCore () { }

		virtual void CheckFilesystem (shared_ptr <VolumeInfo> mountedVolume, bool repair = false) const;
		virtual void DismountFilesystem (const DirectoryPath &mountPoint, bool force) const;
		virtual shared_ptr <VolumeInfo> DismountVolume (shared_ptr <VolumeInfo> mountedVolume, bool ignoreOpenFiles = false, bool syncVolumeInfo = false);
		virtual bool FilesystemSupportsLargeFiles (const FilePath &filePath) const;
		virtual DirectoryPath GetDeviceMountPoint (const DevicePath &devicePath) const;
		virtual uint32 GetDeviceSectorSize (const DevicePath &devicePath) const;
		virtual uint64 GetDeviceSize (const DevicePath &devicePath) const;
		virtual HostDeviceList GetHostDevices (bool pathListOnly = false) const;
		virtual int GetOSMajorVersion () const;
		virtual int GetOSMinorVersion () const;
		virtual VolumeInfoList GetMountedVolumes (const VolumePath &volumePath = VolumePath()) const;
		virtual bool HasAdminPrivileges () const;
		virtual bool IsDevicePresent (const DevicePath &device) const;
		virtual bool IsInPortableMode () const;
		virtual bool IsMountPointAvailable (const DirectoryPath &mountPoint) const;
		virtual bool IsOSVersion (int major, int minor) const;
		virtual bool IsOSVersionLower (int major, int minor) const;
		virtual bool IsPasswordCacheEmpty () const;
		virtual VolumeSlotNumber MountPointToSlotNumber (const DirectoryPath &mountPoint) const;
		virtual shared_ptr <VolumeInfo> MountVolume (MountOptions &options);
		virtual void SetFileOwner (const FilesystemPath &path, const UserId &owner) const;
		virtual DirectoryPath SlotNumberToMountPoint (VolumeSlotNumber slotNumber) const;
		virtual void WipePasswordCache () const;

		virtual bool IsProtectedSystemDirectory (const DirectoryPath &directory) const;
		virtual bool IsDirectoryOnUserPath (const DirectoryPath &directory) const;
	};

	// Installs the Android core as VeraCrypt::Core / VeraCrypt::CoreDirect and
	// starts the random number generator. Safe to call more than once.
	void InitAndroidCore ();

	// JSON describing which hardware crypto paths are actually in use, so the
	// UI can show whether acceleration is active. Example:
	//   {"aes":true,"sha256":true,"sha512":false,"sha512SelfTestFailed":false}
	std::string GetAccelerationInfo ();

	// True when the ARMv8.2 SHA-512 instructions are in use. Always false on
	// targets that are not ARMv8.
	bool IsSha512HardwareEnabled ();

	// Writes one timing line to logcat (tag: VeraCrypt), for example
	//   open: 340 ms (cipher=AES, kdf=HMAC-SHA-512, sha512Hw=1)
	void LogTiming (const char *label, long long milliseconds,
		const std::string &cipher, const std::string &kdf);

	// Turns the key derivation thread pool on or off. With the pool running,
	// VolumeHeader::Decrypt derives every candidate KDF in parallel instead of
	// trying them one after another. This only pays off when the volume does
	// not use the first KDF in the list: a SHA-512 volume is found on the first
	// try either way, so the extra threads are pure overhead there.
	void SetParallelKeyDerivation (bool enabled);
	bool IsParallelKeyDerivationEnabled ();

	// Lets the user turn the ARMv8.2 SHA-512 instructions off. The hardware path
	// is already disabled automatically when its self test fails, so this only
	// exists as an escape hatch for devices that misbehave in ways the known
	// vectors do not catch. Key derivation gets slower when it is off.
	void SetSha512HardwareEnabled (bool enabled);
}

#endif // VC_ANDROID_CORE_H
