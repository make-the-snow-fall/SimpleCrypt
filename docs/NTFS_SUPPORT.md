# NTFS support

## How it works

NTFS volumes are handled inside the app by the vendored libntfs-3g library. The native driver receives read and write callbacks for the decrypted VeraCrypt data area; it does not ask Android to mount the filesystem and does not require Root. The existing Root/dm-crypt path remains available as an alternative on devices with a compatible kernel driver.

The adapter follows the userspace block-device pattern used by [OTG Master](https://github.com/moylali/OTGMaster), an Android app that also opens encrypted storage without Root. Its native bridge was adapted to this project's JNI session and block device.

## Source and license

The NTFS-3G sources and their license notices are in app/src/main/cpp/ntfs-3g. The source is pinned to the upstream version recorded by OTG Master's vendor notes: Tuxera ntfs-3g commit 7f0f841fc52cf719106c5c93bafe465004e36816 (2026.9.28). The Android configuration is in app/src/main/cpp/ntfs/config.h and the native adapter is in app/src/main/cpp/ntfs/NtfsNative.cpp.

libntfs-3g is GPL-2.0-or-later; this project is licensed under GPL-3.0. The upstream COPYING file is kept with the vendored source. The adapted bridge follows the GPL-3.0-or-later license of OTG Master.

## Read and write limits

- NTFS volumes that Windows left hibernated or did not safely eject are mounted read-only. The app does not request NTFS-3G journal recovery that could discard pending Windows metadata.
- EFS-encrypted files cannot be decrypted by this driver.
- Writes to NTFS compressed files are refused. Ordinary uncompressed files support read/write.
- The app has not yet been validated against a broad range of real NTFS volumes and device block sizes; keep backups of important data.
