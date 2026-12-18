/*
 Mounting a VeraCrypt container through the kernel instead of parsing the
 filesystem in user space.

 With root the data area can be handed to dm-crypt, after which the kernel's
 own drivers handle whatever filesystem is inside - NTFS, ext4, f2fs and
 anything else the device supports. That is both faster than decrypting in user
 space and far more capable than the FAT/exFAT parsers this app carries for the
 unrooted case.

 Two details of the dm-ioctl interface were established by tracing dmctl on a
 device and are easy to get wrong:

   - the version has to be announced as 4.0.0, not whatever the NDK headers say
   - only DM_DEV_CREATE carries a UUID; DM_TABLE_LOAD and DM_DEV_RESUME must
     leave it empty or the kernel rejects the call

 Android's dmctl also refuses the "crypt" target even though the kernel
 provides it, so the table has to be loaded through the ioctl directly.
*/

#ifndef VC_ROOT_MOUNT_H
#define VC_ROOT_MOUNT_H

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace vcandroid
{
	class NtfsKernelDriverUnavailable : public std::runtime_error
	{
	public:
		explicit NtfsKernelDriverUnavailable (const std::string &message)
			: std::runtime_error (message)
		{
		}
	};

	// True when a superuser binary is present and grants root to this process.
	bool IsRootAvailable ();

	struct RootMountInfo
	{
		std::string sourcePath;
		std::string loopDevice;
		std::string dmName;
		std::string dmPath;
		std::string mountPoint;
		std::string filesystemType;
		bool isBlockDevice;
		bool mounted;

		RootMountInfo ()
			: isBlockDevice (false), mounted (false)
		{
		}
	};

	// Mounts a volume read-write through dm-crypt and the kernel's filesystem
	// drivers. Throws fat::Error on any failure, having undone whatever was
	// already set up.
	//
	// A container file is attached to a loop device first; a block device such
	// as a USB stick is handed to dm-crypt directly, so no loop is involved.
	//
	// Volumes encrypted with a cipher chain (AES-Twofish and friends) cannot be
	// expressed as a dm-crypt table; those are rejected here and have to go
	// through the user space path instead.
	//
	// helperPath points at the dmhelper binary, which has to be copied out of
	// the APK first: SELinux denies the app access to /dev/device-mapper by
	// device type, so the ioctls have to run in a process started through su.
	RootMountInfo RootMount (
		const std::string &sourcePath,
		bool isBlockDevice,
		const std::vector <uint8_t> &password,
		int pim,
		const std::string &mountPoint,
		const std::string &helperPath);

	// Unmounts and releases the loop and dm devices. Safe to call on an info
	// that was never mounted.
	void RootUnmount (const RootMountInfo &info);

	// --- USB sticks ----------------------------------------------------------
	//
	// Android binds a USB stick to usbfs so that an app can claim it, which
	// keeps the kernel from ever creating a block device for it. Binding the
	// interface to usb-storage instead makes the stick show up as /dev/block/sdX,
	// which is what dm-crypt needs. The app must not hold a USB permission
	// while this is in effect.
	//
	// Returns the whole disk node, for example /dev/block/sdd.
	std::string BindUsbStorage (const std::string &usbInterface);

	// Hands the interface back to usbfs so the app can claim it again.
	void UnbindUsbStorage (const std::string &usbInterface);

	// Picks the partition on a disk that looks encrypted: high entropy and no
	// filesystem signature. Returns an empty string when nothing matches.
	std::string FindEncryptedPartition (const std::string &disk);

	// Undoes whatever a previous run left behind. A crash or a kill leaves the
	// mount, the dm device and the loop device in place, and the stick stays
	// bound to usb-storage, which locks the app's own USB path out. Safe to call
	// when nothing is left over.
	void CleanupStaleRootMounts ();

	// Starts a detached root process that waits for this app to go away and then
	// tears the mounts down. The kernel keeps a dm-crypt mount alive on its own,
	// so a kill would otherwise leave the decrypted data reachable; a watcher
	// that outlives the app is the only way to undo that.
	//
	// scriptPath points at the watchdog script, copied out of the APK first.
	void StartMountWatchdog (int appPid, const std::string &scriptPath);

	// Finds the usb-storage interface of the stick with the given vendor and
	// product id, for example "2-1.4:1.0". The sysfs attributes are not readable
	// by an ordinary app, so this needs root. Returns an empty string when no
	// matching device is plugged in.
	std::string FindUsbStorageInterface (uint16_t vendorId, uint16_t productId);
}

#endif // VC_ROOT_MOUNT_H
