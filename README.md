# SimpleCrypt for Android

[简体中文](docs/README.zh-CN.md)

> **Early-stage software — not recommended for production use.** This project is under active early development and has not been hardened or broadly validated. Use test volumes, keep independent backups, and do not rely on it as the sole way to access important data.

SimpleCrypt is an independent Android app for creating and browsing VeraCrypt volumes. The UI uses Kotlin and Jetpack Compose. Encryption, volume-header processing, and key derivation use a native C++ library built from selected upstream VeraCrypt sources. This is not an official VeraCrypt release.

## Features

- Create and manage file-backed VeraCrypt containers.
- Open containers with a password and PIM, browse directories and files, and import/export files.
- Create, rename, and delete entries in supported user-space filesystems.
- Access USB mass-storage devices through Android USB Host using BOT/SCSI.
- Browse FAT and exFAT volumes through the bundled user-space filesystem implementations.
- Optional Root mounting through Linux dm-crypt and filesystem drivers available in the device kernel.
- Hardware-acceleration status, ARMv8.2 SHA-512 self-test and fallback, optional parallel KDF, and a user-space read-only setting.

## Architecture

~~~mermaid
flowchart TD
    UI["Jetpack Compose UI"] --> VM["VeraViewModel"]
    VM --> SESSION["VeraCryptSession / VolumeCreation"]
    VM --> USB["Android USB Host / BOT-SCSI"]
    SESSION --> JNI["JNI bridge"]
    USB --> JNI
    JNI --> LIB["libveracrypt.so"]
    LIB --> VC["VeraCrypt Core / Crypto / Volume"]
    LIB --> FS["FAT / exFAT user-space filesystem"]
    VM -. "optional Root path" .-> SU["su authorization"]
    SU --> HELPER["dmhelper / device-mapper ioctl"]
    HELPER --> DM["dm-crypt"]
    DM --> SOURCE["loop device for container / block device for USB"]
    SOURCE --> KERNEL["Android kernel filesystem driver"]
    KERNEL --> MOUNT["/sdcard/SimpleCrypt/mounts"]
~~~

The regular path decrypts and reads volume data inside the app process. Root mode asks a superuser manager to configure a kernel dm-crypt mapping and mounts the decrypted filesystem through the Android kernel.

## Root mode

Root mode is optional; regular container browsing and the user-space USB path do not require root.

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
│       │   ├── java/com/simple/crypt/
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

- Root mounting supports only volumes representable by a single dm-crypt cipher; cascaded ciphers are unsupported.
- Root mounts are read-write.
- The bundled user-space filesystem path supports FAT and exFAT; this does not imply support for every filesystem available in Android kernels.
- The regular USB path targets USB Mass Storage BOT and does not implement UASP.
- Device kernel, Android version, Root manager, and SELinux configuration can affect USB and Root features.

## Upstream source and patches

The upstream VeraCrypt checkout is fetched by scripts/fetch_veracrypt.ps1 and kept outside Git. Local Android and performance changes are maintained in patches/. See [VERACRYPT_ANDROID_NOTES.md](VERACRYPT_ANDROID_NOTES.md) for development notes and diagnostic commands.
