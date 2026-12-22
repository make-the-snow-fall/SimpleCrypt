# SnowVault for Android

[简体中文](docs/README.zh-CN.md)

> **Early-stage software — not recommended for production use.** This project is under active early development and has not been hardened or broadly validated. Use test volumes, keep independent backups, and do not rely on it as the sole way to access important data.

SnowVault is an independent Android app for creating and browsing VeraCrypt volumes. The UI uses Kotlin and Jetpack Compose. Encryption, volume-header processing, and key derivation use a native C++ library built from selected upstream VeraCrypt sources. This is not an official VeraCrypt release.

**AI-assisted development (AIGC).** This project uses generative AI to help write code and documentation. Changes are reviewed, and release builds are tested before publication.

## Features

- Create and manage file-backed VeraCrypt containers.
- Open containers with a password and PIM, browse directories and files, and import/export files.
- Open a container directly from a Storage Access Framework (SAF) provider without copying it into the app's container directory; browsing remains in the app.
- Share an unlocked in-app volume with SAF-capable file browsers through a document provider, without staging decrypted files on disk.
- Create, rename, and delete entries in supported user-space filesystems.
- Access USB mass-storage devices through Android USB Host using BOT/SCSI.
- Browse FAT and exFAT through the bundled user-space filesystems; browse and manage NTFS without Root through libntfs-3g.
- Optional Root mounting through Linux dm-crypt and filesystem drivers available in the device kernel.
- NTFS volumes left hibernated or unclean by Windows open read-only. EFS-encrypted files and writes to compressed NTFS files are unsupported.
- Hardware-acceleration status, ARMv8.2 SHA-512 self-test and fallback, optional parallel KDF, and a user-space read-only setting.

## Architecture

~~~mermaid
flowchart TD
    UI["Jetpack Compose UI"] --> VM["VeraViewModel"]
    VM --> SESSION["VeraCryptSession / VolumeCreation"]
    VM --> SAF["Android SAF / ContentResolver"]
    SAF --> SESSION
    VM --> USB["Android USB Host / BOT-SCSI"]
    SESSION --> DOCS["DocumentsProvider / proxy descriptors"]
    SESSION --> JNI["JNI bridge"]
    USB --> JNI
    JNI --> LIB["libveracrypt.so"]
    LIB --> VC["VeraCrypt Core / Crypto / Volume"]
    LIB --> FS["FAT / exFAT / NTFS-3G user-space filesystems"]
    VM -. "optional Root path" .-> SU["su authorization"]
    SU --> HELPER["dmhelper / device-mapper ioctl"]
    HELPER --> DM["dm-crypt"]
    DM --> SOURCE["loop device for container / block device for USB"]
    SOURCE --> KERNEL["Android kernel filesystem driver"]
    KERNEL --> NTFS["NTFS via ntfs3 / ntfs kernel driver (Root)"]
    KERNEL --> MOUNT["/sdcard/SnowVault/mounts"]
~~~

The regular path decrypts and reads volume data inside the app process. NTFS uses the bundled libntfs-3g library in the app process, so it does not need a kernel mount or Root. SAF-opened containers pass an authorized, seekable file descriptor to the native volume backend and are browsed in the app without an intermediate copy. While a user-space volume remains unlocked, the DocumentsProvider exposes its files to SAF-capable file browsers on demand; closing the volume removes the provider root. The Browser screen can open Android's system SAF tree picker at the active volume root. Whether a manufacturer's file manager lists third-party document providers depends on that system app. Root mode asks a superuser manager to configure a kernel dm-crypt mapping and mounts the decrypted filesystem through the Android kernel; Root mounts are not exposed by the provider.

## Root mode

Root mode is optional; regular container browsing, including NTFS through libntfs-3g, and the user-space USB path do not require root.

1. Root the device and install/configure a superuser manager.
2. On the home screen, enable **Use root mount**. Approve the app's request when prompted by the superuser manager.
3. Open a supported container or USB volume and enter its password/PIM.
4. Use the app's **Unmount** action before closing the volume or disconnecting USB storage.

Root mode creates a read-write mount. Changes are written directly to the original container or device. The app uses a loop device for container files and a block device for USB volumes. A helper performs device-mapper ioctls through su because SELinux can prevent the app process from accessing /dev/device-mapper directly.

Important limitations:

- Root mode depends on device-mapper, loop support (for container files), the device's kernel filesystem drivers, and the ROM's SELinux policy.
- VeraCrypt cascaded ciphers, such as AES-Twofish, cannot be represented by this implementation's dm-crypt mapping. Use the regular in-app path for those volumes.
- The app's read-only setting applies to the user-space volume path; Root mounts remain read-write.
- Root USB mounting temporarily hands the interface to the kernel usb-storage driver. The app attempts to restore the binding when unmounting.
- Kernel mounts can outlive the app process. Startup cleanup and a watchdog attempt to release stale mounts, but always unmount normally before disconnecting media.

## Project layout

~~~text
.
├── app/
│   └── src/
│       ├── main/
│       │   ├── java/io/github/make_the_snow_fall/snowvault/
│       │   │   ├── MainActivity.kt
│       │   │   ├── ui/              # Compose screens, ViewModel, theme
│       │   │   ├── vc/              # Native API, sessions, models, container store
│       │   │   └── usb/             # USB BOT/SCSI, block device, partition table
│       │   ├── cpp/                 # JNI, VeraCrypt bridge, filesystems, Root mount
│       │   ├── assets/              # dmhelper and mountwatchdog.sh
│       │   └── res/                 # Android resources
│       ├── test/                    # JVM unit tests
│       └── androidTest/             # Device tests
├── patches/                         # Local patches for upstream VeraCrypt
├── scripts/fetch_veracrypt.ps1      # Sparse upstream checkout and patching
├── gradle/                          # Gradle Wrapper and version catalog
└── VERACRYPT_ANDROID_NOTES.md       # Porting and debugging notes
~~~

## Build

### Requirements

- Windows and PowerShell (the bootstrap script is a PowerShell script).
- JDK 17–22; JDK 21 is recommended. Gradle Wrapper: 8.9.
- Android SDK Platform 34.
- Android NDK 27.0.12077973 and CMake 3.22.1.
- Git and network access for the initial VeraCrypt source checkout.

### Fetch upstream sources

Run from the project root:

~~~powershell
.\scripts\fetch_veracrypt.ps1
~~~

The script creates a shallow sparse checkout under third_party/VeraCrypt and applies patches/*.patch. The checkout is Git-ignored and is not included in this repository.

### Build and install

~~~powershell
.\gradlew.bat :app:assembleDebug --console=plain
adb devices -l
adb -s <serial> install -r app/build/outputs/apk/debug/app-arm64-v8a-debug.apk
~~~

The build creates separate APKs for ARM64 devices and x86_64 emulators in app/build/outputs/apk/debug/.

Run JVM unit tests with:

~~~powershell
.\gradlew.bat :app:testDebugUnitTest
~~~

## Current limitations

- SAF direct open requires a document provider that offers a seekable file descriptor; providers that do not support random access require importing a local copy. Read-write mode also requires provider write access; the user-space read-only setting opens the document read-only. SAF documents are browsed in-app and cannot use Root mounting.
- The DocumentsProvider exposes only the active user-space volume and withdraws its root when that volume closes. The Browser screen can open the system SAF tree picker at that volume; Xiaomi's built-in file manager may still hide third-party roots.
- Root mounting supports only volumes representable by a single dm-crypt cipher; cascaded ciphers are unsupported.
- Root mounts are read-write.
- NTFS is handled by bundled libntfs-3g in user space. Volumes left hibernated or unclean by Windows open read-only; EFS-encrypted files and writes to compressed files are unsupported.
- The regular USB path targets USB Mass Storage BOT and does not implement UASP.
- Device kernel, Android version, Root manager, and SELinux configuration can affect USB and Root features.

## License and dependencies

SnowVault's own code is licensed under the [GNU General Public License v3.0](LICENSE). Third-party code retains its original license and notices.

| Component | Role | License and source |
| --- | --- | --- |
| VeraCrypt | Native container creation, unlocking, and encrypted sector I/O | The build compiles selected upstream sources. Apache-2.0 applies to portions identified as such, and TrueCrypt License 3.0 applies to inherited portions identified in the source. See the [VeraCrypt license](https://github.com/veracrypt/VeraCrypt/blob/master/License.txt) and individual file notices. |
| libntfs-3g | In-app NTFS access | The upstream library is distributed under GPL-2.0-or-later. The bundled source and notices are under [app/src/main/cpp/ntfs-3g](app/src/main/cpp/ntfs-3g). See the [NTFS support notes](docs/NTFS_SUPPORT.md) for the upstream revision. |
| OTG Master | Source of the adapted NTFS JNI bridge and Android build configuration | [GPL-3.0-or-later](https://github.com/moylali/OTGMaster#license). See the [NTFS bridge](app/src/main/cpp/ntfs/NtfsNative.cpp). |
| AndroidX, Jetpack Compose, and Compose Material 3 | Android integration and user interface | [Apache-2.0](https://github.com/androidx/androidx/blob/androidx-main/LICENSE.txt). Direct app dependencies are declared in [app/build.gradle.kts](app/build.gradle.kts). |
| dmhelper | Bundled native executable for optional Root mounting | Included as a [prebuilt asset](app/src/main/assets/dmhelper). Its source and license are not documented in this repository. |

The combined APK includes third-party code. Confirm redistribution rights for the VeraCrypt portions and the bundled helper before publishing it. Provide the corresponding source, build scripts, and applicable license and copyright notices with the release.

## Upstream source and patches

The upstream VeraCrypt checkout is fetched by scripts/fetch_veracrypt.ps1 and kept outside Git. Local Android and performance changes are maintained in patches/. The NTFS driver and provenance are documented in [NTFS support notes](docs/NTFS_SUPPORT.md). See [VERACRYPT_ANDROID_NOTES.md](VERACRYPT_ANDROID_NOTES.md) for development notes and diagnostic commands.

## Star History

[![SnowVault Star History](https://api.star-history.com/svg?repos=make-the-snow-fall/SnowVault&type=date)](https://www.star-history.com/?repos=make-the-snow-fall%2FSnowVault&type=date)
