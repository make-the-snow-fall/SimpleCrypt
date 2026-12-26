#include "vc_root_mount.h"

#include "vc_raw_volume.h"

#include <fat_fs.h>

#include <linux/dm-ioctl.h>

#if defined(VC_VERACRYPT_DIAGNOSTICS)
#include <android/log.h>
#endif

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <set>
#include <vector>

#include <dirent.h>

/* The NDK headers predate this name; the ioctl number is stable. */
#ifndef DM_DEV_RESUME
#define DM_DEV_RESUME _IOWR (DM_IOCTL, 0x07, struct dm_ioctl)
#endif

namespace vcandroid
{
	namespace
	{
		const char *DmControl = "/dev/device-mapper";

		struct CommandResult
		{
			int exitCode;
			std::string output;

			CommandResult ()
				: exitCode (-1)
			{
			}
		};

		// Quote both the filename for the root shell and the command for popen.
		std::string ShellArgument (const std::string &value)
		{
			std::string quoted = "'";
			for (char c : value)
			{
				if (c == '\'')
					quoted += "'\\''";
				else
					quoted += c;
			}
			return quoted + "'";
		}

		CommandResult RunAsRoot (const std::string &command)
		{
			CommandResult result;
			std::string full = "su -c " + ShellArgument (command) + " 2>&1";

			FILE *pipe = popen (full.c_str (), "r");

			if (!pipe)
				return result;

			char buffer[512];

			while (fgets (buffer, sizeof (buffer), pipe))
				result.output += buffer;

			int status = pclose (pipe);
			result.exitCode = WIFEXITED (status) ? WEXITSTATUS (status) : -1;

			return result;
		}

		void RunAsRootOrThrow (const std::string &command)
		{
			CommandResult result = RunAsRoot (command);

			if (result.exitCode != 0)
			{
				throw fat::Error ("root command failed: " + command
					+ " -> " + result.output);
			}
		}

		// Runs a command through su with its stdin redirected from a file. Piping
		// the parameters in does not work: su may read stdin itself and consume
		// them, so the helper ends up seeing nothing and the caller sees an empty
		// output even though the command ran.
		//
		// The file has to live where the app can write, which rules out
		// /data/local/tmp; the directory holding the helper is used instead.
		CommandResult RunAsRootWithInput (const std::string &command,
			const std::string &input, const std::string &paramDir)
		{
			CommandResult result;

			std::string templatePath = paramDir + "/dmparams-XXXXXX";
			std::vector <char> pathTemplate (templatePath.begin (), templatePath.end ());
			pathTemplate.push_back ('\0');

			int fd = mkstemp (pathTemplate.data ());

			if (fd < 0)
			{
				result.output = "cannot create a parameter file in " + paramDir;
				return result;
			}

			ssize_t written = write (fd, input.data (), input.size ());
			close (fd);

			if (written < 0 || static_cast <size_t> (written) != input.size ())
			{
				unlink (pathTemplate.data ());
				result.output = "cannot write the parameter file";
				return result;
			}

			// The file holds the key, so it is removed as soon as the command is
			// done with it.
			result = RunAsRoot (command + " < " + pathTemplate.data ());
			unlink (pathTemplate.data ());

			return result;
		}

		void MakeUuid (char *out, size_t size)
		{
			unsigned int a = static_cast <unsigned int> (rand ());
			unsigned int b = static_cast <unsigned int> (rand ());
			unsigned int c = static_cast <unsigned int> (rand ());
			unsigned int d = static_cast <unsigned int> (rand ());
			unsigned long long e =
				(static_cast <unsigned long long> (rand ()) << 32)
				| static_cast <unsigned int> (rand ());

			snprintf (out, size, "%08x-%04x-%04x-%04x-%012llx",
				a, b & 0xFFFF, c & 0xFFFF, d & 0xFFFF, e & 0xFFFFFFFFFFFFULL);
		}

		void InitIoctl (struct dm_ioctl *dmi, size_t size,
			const char *name, const char *uuid)
		{
			memset (dmi, 0, size);

			// libdm announces 4.0.0; the kernel answers with its own version.
			dmi->version[0] = 4;
			dmi->version[1] = 0;
			dmi->version[2] = 0;

			dmi->data_size = static_cast <uint32_t> (size);
			dmi->data_start = static_cast <uint32_t> (sizeof (struct dm_ioctl));

			if (name)
				strncpy (dmi->name, name, sizeof (dmi->name) - 1);

			// Only DM_DEV_CREATE passes a UUID. Later calls have to leave it
			// empty or the kernel treats them as a rename and rejects them.
			if (uuid)
				strncpy (dmi->uuid, uuid, sizeof (dmi->uuid) - 1);
		}

		// Picks a loop device the system is not already using and makes sure its
		// node exists. Android keeps most of the low numbered ones busy for its
		// own purposes, so the search starts further up.
		std::string FindFreeLoop ()		{
			CommandResult used = RunAsRoot ("losetup -a");

			for (int i = 33; i < 96; i++)
			{
				char name[32];
				snprintf (name, sizeof (name), "loop%d", i);

				if (used.output.find (std::string (name) + ":") != std::string::npos)
					continue;

				std::string node = std::string ("/dev/block/") + name;

				// The node is often missing even though the kernel supports the
				// device, so it is created on demand.
				char command[160];
				snprintf (command, sizeof (command),
					"mknod %s b 7 %d 2>/dev/null; true", node.c_str (), i);
				RunAsRoot (command);

				return node;
			}

			throw fat::Error ("no free loop device is available");
		}

		// Whole disks only, so sdd is listed but sdd1 is not. The listing goes
		// through su because the app's SELinux domain may not be allowed to walk
		// /dev/block either.
		std::set <std::string> ListWholeDisks ()
		{
			std::set <std::string> result;
			CommandResult listing = RunAsRoot ("ls /dev/block/");

			size_t position = 0;

			while (position < listing.output.size ())
			{
				size_t end = listing.output.find ('\n', position);

				if (end == std::string::npos)
					end = listing.output.size ();

				std::string name = listing.output.substr (position, end - position);
				position = end + 1;

				if (name.size () < 3 || name.compare (0, 2, "sd") != 0)
					continue;

				bool whole = true;

				for (size_t i = 2; i < name.size (); i++)
				{
					if (name[i] < 'a' || name[i] > 'z')
					{
						whole = false;
						break;
					}
				}

				if (whole)
					result.insert (name);
			}

			return result;
		}

		double ShannonEntropy (const uint8_t *data, size_t length)
		{
			if (length == 0)
				return 0.0;

			size_t counts[256];
			memset (counts, 0, sizeof (counts));

			for (size_t i = 0; i < length; i++)
				counts[data[i]]++;

			double entropy = 0.0;

			for (size_t i = 0; i < 256; i++)
			{
				if (counts[i] == 0)
					continue;

				double p = static_cast <double> (counts[i]) / static_cast <double> (length);
				entropy -= p * (log (p) / log (2.0));
			}

			return entropy;
		}

		// FAT, NTFS and exFAT all leave a recognisable name in the boot sector.
		bool HasFileSystemSignature (const uint8_t *sector)
		{
			if (memcmp (sector + 3, "NTFS    ", 8) == 0)
				return true;

			if (memcmp (sector + 3, "EXFAT   ", 8) == 0)
				return true;

			if (memcmp (sector + 54, "FAT", 3) == 0)
				return true;

			if (memcmp (sector + 82, "FAT32", 5) == 0)
				return true;

			return false;
		}

		// A block device is only readable by root, so the first sectors are
		// fetched through su and decoded from hex.
		std::vector <uint8_t> ReadFirstSectors (const std::string &partition, size_t bytes)		{
			std::vector <uint8_t> result;

			char command[512];
			snprintf (command, sizeof (command),
				"dd if=%s bs=512 count=%zu 2>/dev/null | od -An -v -tx1",
				partition.c_str (), bytes / 512);

			CommandResult data = RunAsRoot (command);

			size_t position = 0;

			while (position < data.output.size ())
			{
				// od prints one line of space separated hex pairs.
				size_t end = data.output.find ('\n', position);

				if (end == std::string::npos)
					end = data.output.size ();

				std::string line = data.output.substr (position, end - position);
				position = end + 1;

				size_t i = 0;

				while (i < line.size ())
				{
					while (i < line.size () && (line[i] == ' ' || line[i] == '\t'))
						i++;

					if (i + 1 >= line.size ())
						break;

					auto hexValue = [] (char c) -> int
					{
						if (c >= '0' && c <= '9') return c - '0';
						if (c >= 'a' && c <= 'f') return c - 'a' + 10;
						if (c >= 'A' && c <= 'F') return c - 'A' + 10;
						return -1;
					};

					int high = hexValue (line[i]);
					int low = hexValue (line[i + 1]);

					if (high < 0 || low < 0)
						break;

					result.push_back (static_cast <uint8_t> (high * 16 + low));
					i += 2;
				}
			}

			return result;
		}

		// Reads a block device on behalf of the app. The app's SELinux domain
		// cannot open /dev/block/sdX, so every access is proxied through su. Only
		// the header is ever read this way, which keeps the cost acceptable.
		class RootBlockDevice : public RawBlockDevice
		{
		public:
			explicit RootBlockDevice (const std::string &path)
				: path_ (path)
			{
			}

			virtual uint64_t Size () const
			{
				CommandResult result = RunAsRoot ("blockdev --getsize64 " + path_);
				return strtoull (result.output.c_str (), nullptr, 10);
			}

			virtual uint32_t SectorSize () const
			{
				return 512;
			}

			virtual void Read (uint64_t offset, uint8_t *buffer, size_t length)
			{
				if (length == 0)
					return;

				char command[512];
				snprintf (command, sizeof (command),
					"dd if=%s bs=1 skip=%llu count=%zu 2>/dev/null | od -An -v -tx1",
					path_.c_str (),
					static_cast <unsigned long long> (offset), length);

				CommandResult data = RunAsRoot (command);

				size_t written = 0;
				size_t position = 0;

				while (position < data.output.size () && written < length)
				{
					size_t end = data.output.find ('\n', position);

					if (end == std::string::npos)
						end = data.output.size ();

					std::string line = data.output.substr (position, end - position);
					position = end + 1;

					size_t i = 0;

					while (i < line.size () && written < length)
					{
						while (i < line.size () && (line[i] == ' ' || line[i] == '\t'))
							i++;

						if (i + 1 >= line.size ())
							break;

						auto hexValue = [] (char c) -> int
						{
							if (c >= '0' && c <= '9') return c - '0';
							if (c >= 'a' && c <= 'f') return c - 'a' + 10;
							if (c >= 'A' && c <= 'F') return c - 'A' + 10;
							return -1;
						};

						int high = hexValue (line[i]);
						int low = hexValue (line[i + 1]);

						if (high < 0 || low < 0)
							break;

						buffer[written++] = static_cast <uint8_t> (high * 16 + low);
						i += 2;
					}
				}

				if (written < length)
				{
					throw fat::Error ("short read from " + path_ + ": wanted "
						+ std::to_string (length) + " bytes, got "
						+ std::to_string (written));
				}
			}

			virtual void Write (uint64_t, const uint8_t *, size_t)
			{
				throw fat::Error ("this block device is opened read-only");
			}

		private:
			std::string path_;
		};

		// Partition names of one disk, taken from /proc/partitions so that the
		// numbering matches what the kernel created. The app's SELinux domain
		// cannot read that file, so it goes through su.
		std::vector <std::string> ListPartitions (const std::string &disk)
		{
			std::vector <std::string> result;
			std::string base = disk;

			size_t slash = base.find_last_of ('/');

			if (slash != std::string::npos)
				base = base.substr (slash + 1);

			CommandResult listing = RunAsRoot ("cat /proc/partitions");

			size_t position = 0;

			while (position < listing.output.size ())
			{
				size_t end = listing.output.find ('\n', position);

				if (end == std::string::npos)
					end = listing.output.size ();

				std::string line = listing.output.substr (position, end - position);
				position = end + 1;

				unsigned int major = 0, minor = 0;
				unsigned long long blocks = 0;
				char name[128];

				if (sscanf (line.c_str (), "%u %u %llu %127s",
					&major, &minor, &blocks, name) != 4)
					continue;

				std::string candidate = name;

				// A partition of sdd starts with sdd and continues with digits.
				if (candidate.size () > base.size ()
					&& candidate.compare (0, base.size (), base) == 0)
				{
					bool digits = true;

					for (size_t i = base.size (); i < candidate.size (); i++)
					{
						if (candidate[i] < '0' || candidate[i] > '9')
						{
							digits = false;
							break;
						}
					}

					if (digits)
						result.push_back ("/dev/block/" + candidate);
				}
			}

			return result;
		}
	}

	bool IsRootAvailable ()
	{
		CommandResult result = RunAsRoot ("id -u");

		return result.exitCode == 0
			&& result.output.find ("0") != std::string::npos;
	}

	RootMountInfo RootMount (
		const std::string &sourcePath,
		bool isBlockDevice,
		const std::vector <uint8_t> &password,
		int pim,
		const std::string &mountPoint,
		const std::string &helperPath)
	{
		RootMountInfo result;
		result.sourcePath = sourcePath;
		result.isBlockDevice = isBlockDevice;
		result.mountPoint = mountPoint;

		if (!IsRootAvailable ())
			throw fat::Error ("root access is not available");

		// The header is decrypted here only to learn the XTS key and the layout;
		// the volume itself is handed to the kernel afterwards.
		std::string dmCipher;
		std::string xtsKeyHex;
		std::string filesystemType;
		uint64_t dataOffset = 0;
		uint64_t dataSize = 0;
		uint32_t sectorSize = 0;

		{
			// The app cannot open a block device itself, so the header is read
			// through su. This covers both a container file and a stick.
			std::shared_ptr <RawBlockDevice> device;

			if (isBlockDevice)
				device = std::make_shared <RootBlockDevice> (sourcePath);
			else
				device = std::make_shared <FileRawBlockDevice> (sourcePath);

			std::shared_ptr <RawVolume> volume =
				RawVolume::Open (device, password, pim, false);

			const RawVolumeInfo &info = volume->Info ();

			if (info.dmCipher.empty ())
			{
				throw fat::Error ("this volume uses a cipher chain that dm-crypt "
					"cannot express; open it without root instead");
			}

			dmCipher = info.dmCipher;
			xtsKeyHex = info.xtsKeyHex;
			dataOffset = info.dataOffset;
			dataSize = info.dataSize;
			sectorSize = info.sectorSize;

			// Detect NTFS from the decrypted boot sector so the kernel can use
			// the correct driver instead of relying on mount's auto-probing.
			if (sectorSize != 0)
			{
				std::vector <uint8_t> bootSector (sectorSize);
				volume->ReadData (0, bootSector.data (), bootSector.size ());
				if (bootSector.size () >= 11
					&& memcmp (bootSector.data () + 3, "NTFS    ", 8) == 0)
				{
					filesystemType = "ntfs";
					result.filesystemType = "NTFS";
				}
			}
		}

		if (sectorSize == 0 || dataSize == 0)
			throw fat::Error ("the volume reports an empty data area");

		// VeraCrypt numbers the XTS units from the start of the volume, so the
		// device offset and the IV offset are both the data area's sector index.
		uint64_t offsetSectors = dataOffset / sectorSize;
		uint64_t dataSectors = dataSize / sectorSize;

		int fd = -1;

		try
		{
			// A container file needs a loop device; a block device is already one.
			std::string dmDevice;

			if (isBlockDevice)
			{
				dmDevice = sourcePath;
			}
			else
			{
				result.loopDevice = FindFreeLoop ();

				RunAsRootOrThrow ("losetup " + result.loopDevice
					+ " " + ShellArgument (sourcePath));

				dmDevice = result.loopDevice;
			}

			// Every mount needs its own device name, including two started in the
			// same second by the same process.
			static std::atomic <unsigned int> mountCounter (0);

			char nameBuffer[80];
			snprintf (nameBuffer, sizeof (nameBuffer), "snowvault%lld_%u",
				static_cast <long long> (time (nullptr)),
				mountCounter.fetch_add (1));
			result.dmName = nameBuffer;

			// The ioctls have to run in a process started through su, because
			// SELinux denies the app access to /dev/device-mapper by device type.
			// The key travels on stdin so it never shows up in the process list.
			std::string input;
			input += result.dmName + "\n";
			input += std::to_string (dataSectors) + "\n";
			input += dmCipher + "\n";
			input += xtsKeyHex + "\n";
			input += std::to_string (offsetSectors) + "\n";
			input += dmDevice + "\n";
			input += std::to_string (offsetSectors) + "\n";

#if defined(VC_VERACRYPT_DIAGNOSTICS)
			__android_log_print (ANDROID_LOG_INFO, "VeraCrypt",
				"dmhelper params: name=%s sectors=%llu cipher=%s keyHexLen=%zu "
				"ivOffset=%llu device=%s offset=%llu dataOffset=%llu sectorSize=%u",
				result.dmName.c_str (),
				static_cast <unsigned long long> (dataSectors),
				dmCipher.c_str (), xtsKeyHex.size (),
				static_cast <unsigned long long> (offsetSectors),
				dmDevice.c_str (),
				static_cast <unsigned long long> (offsetSectors),
				static_cast <unsigned long long> (dataOffset), sectorSize);
#endif

			// The parameter file goes next to the helper, which is the one place
			// the app can write and root can read.
			size_t slash = helperPath.find_last_of ('/');
			std::string paramDir = slash == std::string::npos
				? std::string (".")
				: helperPath.substr (0, slash);

			CommandResult dm = RunAsRootWithInput (helperPath, input, paramDir);

#if defined(VC_VERACRYPT_DIAGNOSTICS)
			__android_log_print (ANDROID_LOG_INFO, "VeraCrypt",
				"dmhelper result: exitCode=%d outputLen=%zu output=[%s]",
				dm.exitCode, dm.output.size (), dm.output.c_str ());
#endif

			if (dm.exitCode != 0)
				throw fat::Error ("dm-crypt setup failed: " + dm.output);

			// The helper prints the device node on its first line. Taking the part
			// after the last newline would yield an empty string, because the
			// output ends with one.
			size_t newline = dm.output.find ('\n');
			result.dmPath = newline == std::string::npos
				? dm.output
				: dm.output.substr (0, newline);

			while (!result.dmPath.empty ()
				&& (result.dmPath.back () == '\r' || result.dmPath.back () == ' '))
				result.dmPath.pop_back ();

			if (result.dmPath.empty ())
				throw fat::Error ("dm-crypt setup produced no device node");

			// 4. mount the decrypted device
			RunAsRootOrThrow ("mkdir -p \"" + mountPoint + "\"");

			// The app runs in its own mount namespace, so a plain mount would be
			// invisible to every other process - a file manager would show an empty
			// folder. nsenter moves the mount into init's namespace, which is the
			// one the rest of the system shares. The "--" is required, otherwise
			// nsenter claims the mount options as its own.
			const std::string nsenter = "nsenter -t 1 -m -- ";

			// FAT and exFAT derive their permissions from the mount options, so
			// umask is what makes the content readable by other apps. NTFS and
			// ext4 do not accept that option, which is why the plain mount is
			// tried as well before giving up.
			const std::string mountTarget = result.dmPath + " \"" + mountPoint + "\"";
			CommandResult mounted;

			if (filesystemType == "ntfs")
			{
				// NTFS3 is the modern read/write kernel driver. Older kernels may
				// expose the legacy driver as "ntfs", so try that only if ntfs3
				// cannot mount the volume.
				mounted = RunAsRoot (nsenter + "mount -t ntfs3 -o iocharset=utf8,umask=000 "
					+ mountTarget);
				if (mounted.exitCode != 0)
					mounted = RunAsRoot (nsenter + "mount -t ntfs3 " + mountTarget);
				if (mounted.exitCode != 0)
					mounted = RunAsRoot (nsenter + "mount -t ntfs -o iocharset=utf8,umask=000 "
						+ mountTarget);
				if (mounted.exitCode != 0)
					mounted = RunAsRoot (nsenter + "mount -t ntfs " + mountTarget);

				if (mounted.exitCode != 0)
					throw NtfsKernelDriverUnavailable (
						"NTFS detected, but neither the ntfs3 nor ntfs kernel driver "
						"could mount it: " + mounted.output);
			}
			else
			{
				mounted = RunAsRoot (nsenter + "mount -o umask=000 "
					+ mountTarget);

				if (mounted.exitCode != 0)
					RunAsRootOrThrow (nsenter + "mount " + mountTarget);
			}

			// Covers the filesystems that ignore umask, and any entry the mount
			// left owned by root. A file manager shows an empty folder otherwise,
			// even though the files are there.
			RunAsRoot ("chmod -R 777 \"" + mountPoint + "\" 2>/dev/null; true");

			// The directories leading to the mount are created on the FUSE layer,
			// which gives them the app's own owner and mode 770. Another app - a
			// file manager moving files between two mounts - cannot walk into
			// them until they are opened up as well.
			RunAsRoot ("chmod 777 /storage/emulated/0/SnowVault "
				"/storage/emulated/0/SnowVault/mounts 2>/dev/null; true");

			result.mounted = true;

			return result;
		}
		catch (...)
		{
			if (fd >= 0)
				close (fd);

			// Undo in reverse order so nothing is left behind.
			if (!result.dmName.empty ())
				RunAsRoot ("dmctl delete " + result.dmName);

			if (!result.loopDevice.empty ())
				RunAsRoot ("losetup -d " + result.loopDevice);

			throw;
		}
	}

	void RootUnmount (const RootMountInfo &info)
	{
		if (!info.mounted)
			return;

		const std::string nsenter = "nsenter -t 1 -m -- ";

		if (!info.mountPoint.empty ())
			RunAsRootOrThrow (nsenter + "umount " + ShellArgument (info.mountPoint));

		if (!info.dmName.empty ())
			RunAsRootOrThrow ("dmctl delete " + ShellArgument (info.dmName));

		if (!info.loopDevice.empty ())
			RunAsRootOrThrow ("losetup -d " + ShellArgument (info.loopDevice));
	}

	// --- USB sticks ------------------------------------------------------------

	std::string BindUsbStorage (const std::string &usbInterface)
	{
		if (!IsRootAvailable ())
			throw fat::Error ("root access is not available");

		std::set <std::string> before = ListWholeDisks ();

		// The interface is still held by usbfs at this point, so binding it to
		// usb-storage directly would fail with EBUSY. It has to be released
		// first, which is also what makes the app's own USB handle stop working.
		RunAsRoot ("echo " + usbInterface
			+ " > /sys/bus/usb/drivers/usbfs/unbind");

		RunAsRootOrThrow ("echo " + usbInterface
			+ " > /sys/bus/usb/drivers/usb-storage/bind");

		// The kernel needs a moment to probe the stick and create the node.
		for (int attempt = 0; attempt < 50; attempt++)
		{
			usleep (100000);

			std::set <std::string> now = ListWholeDisks ();

			for (std::set <std::string>::const_iterator it = now.begin ();
				it != now.end (); ++it)
			{
				if (before.find (*it) == before.end ())
					return "/dev/block/" + *it;
			}
		}

		throw fat::Error ("the USB stick did not appear as a block device");
	}

	void UnbindUsbStorage (const std::string &usbInterface)
	{
		const std::string driver = "/sys/bus/usb/drivers/usb-storage/";
		if (!IsRootAvailable ())
			throw fat::Error ("root access is no longer available");

		const std::string boundInterface = ShellArgument (driver + usbInterface);
		RunAsRootOrThrow ("test ! -e " + boundInterface + " || echo "
			+ ShellArgument (usbInterface) + " > " + driver + "unbind");

		// Handing the interface back to usbfs is what lets the app claim the
		// stick again through UsbDeviceConnection.
		RunAsRoot ("echo " + usbInterface
			+ " > /sys/bus/usb/drivers/usbfs/bind");
	}

	void CleanupStaleRootMounts ()
	{
		if (!IsRootAvailable ())
			return;

		// Every device this app creates is named snowvault<timestamp>, so the
		// leftovers can be recognised without any state of our own.
		CommandResult devices = RunAsRoot ("dmctl list devices");

		size_t position = 0;

		while (position < devices.output.size ())
		{
			size_t end = devices.output.find ('\n', position);

			if (end == std::string::npos)
				end = devices.output.size ();

			std::string line = devices.output.substr (position, end - position);
			position = end + 1;

			if (line.compare (0, 9, "snowvault") != 0)
				continue;

			size_t colon = line.find (':');
			std::string name = colon == std::string::npos
				? line
				: line.substr (0, colon);

			// Unmount first: the dm device cannot be removed while it is in use,
			// and the mount lives in init's namespace.
			CommandResult mounts = RunAsRoot ("grep " + name + " /proc/mounts");

			size_t mountPosition = 0;

			while (mountPosition < mounts.output.size ())
			{
				size_t mountEnd = mounts.output.find ('\n', mountPosition);

				if (mountEnd == std::string::npos)
					mountEnd = mounts.output.size ();

				std::string mountLine = mounts.output.substr (
					mountPosition, mountEnd - mountPosition);
				mountPosition = mountEnd + 1;

				// The second field is the mount point.
				size_t firstSpace = mountLine.find (' ');

				if (firstSpace == std::string::npos)
					continue;

				size_t secondSpace = mountLine.find (' ', firstSpace + 1);

				if (secondSpace == std::string::npos)
					continue;

				std::string mountPoint = mountLine.substr (
					firstSpace + 1, secondSpace - firstSpace - 1);

				RunAsRoot ("nsenter -t 1 -m -- umount " + mountPoint);
			}

			RunAsRoot ("dmctl delete " + name);
		}

		// A stick left bound to usb-storage keeps the app's own USB path from
		// working, so every interface is handed back.
		CommandResult interfaces = RunAsRoot ("ls /sys/bus/usb/devices/");

		size_t interfacePosition = 0;

		while (interfacePosition < interfaces.output.size ())
		{
			size_t end = interfaces.output.find ('\n', interfacePosition);

			if (end == std::string::npos)
				end = interfaces.output.size ();

			std::string name = interfaces.output.substr (
				interfacePosition, end - interfacePosition);
			interfacePosition = end + 1;

			if (name.find (':') == std::string::npos)
				continue;

			CommandResult driver = RunAsRoot ("readlink /sys/bus/usb/devices/"
				+ name + "/driver");

			if (driver.output.find ("usb-storage") != std::string::npos)
				UnbindUsbStorage (name);
		}

		// Every mount attempt creates a directory under /sdcard, and a failed one
		// leaves it behind empty. rmdir only removes empty directories, so a
		// directory that is still a mount point is left alone.
		CommandResult directories = RunAsRoot ("ls /storage/emulated/0/SnowVault/mounts/");

		size_t directoryPosition = 0;

		while (directoryPosition < directories.output.size ())
		{
			size_t end = directories.output.find ('\n', directoryPosition);

			if (end == std::string::npos)
				end = directories.output.size ();

			std::string name = directories.output.substr (
				directoryPosition, end - directoryPosition);
			directoryPosition = end + 1;

			if (name.empty ())
				continue;

			RunAsRoot ("rmdir /storage/emulated/0/SnowVault/mounts/" + name);
		}

		// A container mount goes through a loop device, and a crash leaves that
		// attached too. Only loops backed by this app's own container directory
		// are touched, so the ones the system uses stay alone.
		CommandResult loops = RunAsRoot ("losetup -a");

		size_t loopPosition = 0;

		while (loopPosition < loops.output.size ())
		{
			size_t end = loops.output.find ('\n', loopPosition);

			if (end == std::string::npos)
				end = loops.output.size ();

			std::string line = loops.output.substr (loopPosition, end - loopPosition);
			loopPosition = end + 1;

			if (line.find ("/files/containers/") == std::string::npos)
				continue;

			size_t colon = line.find (':');

			if (colon == std::string::npos)
				continue;

			RunAsRoot ("losetup -d " + line.substr (0, colon));
		}
	}

	void StartMountWatchdog (int appPid, const std::string &scriptPath)
	{
		if (!IsRootAvailable ())
			return;

		// setsid puts the watcher in its own session, so it is not taken down with
		// the app's process group. The redirections keep popen from waiting on a
		// pipe the background process still holds open.
		char command[512];
		snprintf (command, sizeof (command),
			"setsid sh %s %d < /dev/null > /dev/null 2>&1 &",
			scriptPath.c_str (), appPid);

		RunAsRoot (command);
	}

	std::string FindEncryptedPartition (const std::string &disk)
	{
		std::vector <std::string> partitions = ListPartitions (disk);
		for (size_t i = 0; i < partitions.size (); i++)
		{
			std::vector <uint8_t> sector = ReadFirstSectors (partitions[i], 4096);

			if (sector.size () < 512)
				continue;

			// A filesystem announces itself in the boot sector; an encrypted
			// volume has no signature and looks like noise instead.
			if (HasFileSystemSignature (sector.data ()))
				continue;

			if (ShannonEntropy (sector.data (), sector.size ()) > 7.5)
				return partitions[i];
		}

		return std::string ();
	}

	std::string FindUsbStorageInterface (uint16_t vendorId, uint16_t productId)
	{
		if (!IsRootAvailable ())
			throw fat::Error ("root access is not available");

		char wanted[16];
		snprintf (wanted, sizeof (wanted), "%04x", vendorId);
		std::string wantedVendor = wanted;

		snprintf (wanted, sizeof (wanted), "%04x", productId);
		std::string wantedProduct = wanted;

		// The app's own SELinux domain may not be allowed to walk sysfs, so the
		// listing goes through su as well.
		CommandResult listing = RunAsRoot ("ls /sys/bus/usb/devices/");

		if (listing.exitCode != 0)
			throw fat::Error ("cannot read the USB device list");

		std::vector <std::string> devices;
		size_t position = 0;

		while (position < listing.output.size ())
		{
			size_t end = listing.output.find ('\n', position);

			if (end == std::string::npos)
				end = listing.output.size ();

			std::string name = listing.output.substr (position, end - position);
			position = end + 1;

			if (name.empty ())
				continue;

			// Skip interfaces (they contain a colon) and the root hubs (usbN).
			if (name.find (':') != std::string::npos)
				continue;

			if (name.compare (0, 3, "usb") == 0)
				continue;

			devices.push_back (name);
		}

		for (size_t i = 0; i < devices.size (); i++)
		{
			std::string base = "/sys/bus/usb/devices/" + devices[i];

			CommandResult vendor = RunAsRoot ("cat " + base + "/idVendor");
			CommandResult product = RunAsRoot ("cat " + base + "/idProduct");

			// The values carry a trailing newline.
			std::string vendorText = vendor.output.substr (0, vendor.output.find ('\n'));
			std::string productText = product.output.substr (0, product.output.find ('\n'));

			if (vendorText != wantedVendor || productText != wantedProduct)
				continue;

			// A mass storage stick exposes a single interface, which is the one
			// that has to be handed to usb-storage.
			std::string interfaceName = devices[i] + ":1.0";
			std::string interfacePath = "/sys/bus/usb/devices/" + interfaceName;

			CommandResult exists = RunAsRoot ("test -d " + interfacePath
				+ " && echo yes");

			if (exists.output.find ("yes") == std::string::npos)
				continue;

			// Two sticks of the same model share a vendor and product id, so the
			// one already handed to usb-storage has to be skipped or the second
			// mount would reuse the first one's device.
			CommandResult bound = RunAsRoot ("readlink " + interfacePath + "/driver");

			if (bound.output.find ("usb-storage") != std::string::npos)
				continue;

			return interfaceName;
		}

		return std::string ();
	}
}
