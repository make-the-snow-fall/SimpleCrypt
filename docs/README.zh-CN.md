# SnowVault Android 项目说明

[English](../README.md)

> **项目处于早期开发阶段，不建议用于正式用途。** 当前实现仍在开发中，尚未经过充分加固和广泛验证。请只使用测试卷，保留独立备份，不要把本项目作为访问重要数据的唯一方式。

SnowVault 是一款独立的 Android VeraCrypt 容器创建与浏览应用。界面使用 Kotlin 和 Jetpack Compose；加密、卷头处理和密钥派生由基于部分 VeraCrypt 上游源码构建的 C++ 原生库完成。本项目不是 VeraCrypt 官方版本。

**AI 辅助开发声明（AIGC）。** 本项目使用生成式 AI 辅助编写代码和文档。项目改动会经过审查，发布版本会在测试通过后发行。

## 功能

- 创建和管理基于文件的 VeraCrypt 容器。
- 使用密码和 PIM 打开容器，浏览目录和文件，并导入/导出文件。
- 可通过 Storage Access Framework (SAF) 直接打开文件提供方中的容器，无需复制到应用容器目录；内容仍在应用内浏览。
- 通过 DocumentsProvider 把当前已解锁的应用内卷提供给支持 SAF 的文件管理器，按需读写，不在磁盘暂存明文。
- 在支持的用户态文件系统中创建、重命名和删除条目。
- 通过 Android USB Host 访问 USB 大容量存储设备，采用 BOT/SCSI。
- 通过内置用户态文件系统浏览 FAT 和 exFAT；通过 libntfs-3g 在无 Root 模式下浏览和管理 NTFS。
- 可选 Root 挂载：使用 Linux dm-crypt 和设备内核提供的文件系统驱动。
- Windows 休眠或异常断开后的 NTFS 卷会以只读方式打开；不支持 EFS 加密文件，也不支持写入 NTFS 压缩文件。
- 显示硬件加速状态；包含 ARMv8.2 SHA-512 自检与回退、可选并行 KDF，以及用户态只读设置。

## 架构

~~~mermaid
flowchart TD
    UI["Jetpack Compose 界面"] --> VM["VeraViewModel"]
    VM --> SESSION["VeraCryptSession / VolumeCreation"]
    VM --> SAF["Android SAF / ContentResolver"]
    SAF --> SESSION
    VM --> USB["Android USB Host / BOT-SCSI"]
    SESSION --> DOCS["DocumentsProvider / 代理文件描述符"]
    SESSION --> JNI["JNI 桥接层"]
    USB --> JNI
    JNI --> LIB["libveracrypt.so"]
    LIB --> VC["VeraCrypt Core / Crypto / Volume"]
    LIB --> FS["FAT / exFAT / NTFS-3G 用户态文件系统"]
    VM -. "可选 Root 路径" .-> SU["su 授权"]
    SU --> HELPER["dmhelper / device-mapper ioctl"]
    HELPER --> DM["dm-crypt"]
    DM --> SOURCE["容器文件使用 loop / USB 使用块设备"]
    SOURCE --> KERNEL["Android 内核文件系统驱动"]
    KERNEL --> NTFS["NTFS 内核驱动（Root）"]
    KERNEL --> MOUNT["/sdcard/SnowVault/mounts"]
~~~

普通路径由应用进程解密并读取卷数据。NTFS 通过应用进程中的 libntfs-3g 访问，不需要内核挂载或 Root。通过 SAF 打开的容器会把已授权且支持随机访问的文件描述符交给原生卷后端，无需中间复制，并在应用内浏览。用户态卷保持解锁时，DocumentsProvider 会按需向支持 SAF 的文件管理器提供卷内文件；关闭卷后会撤销该入口。浏览页也可以打开 Android 系统 SAF 目录选择界面，并定位到当前卷；厂商文件管理器是否显示第三方文档源取决于系统实现。Root 模式会请求 Root 管理器授权，通过内核 dm-crypt 建立映射，再由 Android 内核挂载解密后的文件系统；Root 挂载不通过该 provider 暴露。

## Root 模式

Root 模式为可选功能；普通容器浏览（包括通过 libntfs-3g 浏览 NTFS）和用户态 USB 路径不需要 Root。

1. 为设备获取 Root 权限并安装/配置 Root 管理器。
2. 在应用主页打开 **“使用 root 挂载”**，并在 Root 管理器弹出请求时授予权限。
3. 打开支持的容器或 USB 卷，输入密码和 PIM。
4. 关闭卷或拔出 USB 存储前，先使用应用中的 **“卸载”** 操作。

Root 模式采用读写挂载，改动会直接写入原容器或设备。容器文件通过 loop 设备接入，USB 卷通过块设备接入。由于 SELinux 可能禁止应用进程直接访问 /dev/device-mapper，项目通过 su 启动 helper 执行 device-mapper ioctl。

需要注意：

- Root 模式依赖设备的 device-mapper、loop（容器文件场景）、内核文件系统驱动和 ROM 的 SELinux 策略。
- AES-Twofish 等 VeraCrypt 多算法级联无法用当前 dm-crypt 映射表示；这类卷请使用普通应用内路径。
- 应用只读设置适用于用户态卷访问；Root 挂载仍为读写。
- Root USB 挂载会暂时把 USB 接口交给内核 usb-storage 驱动；卸载时应用会尝试恢复原有绑定。
- 内核挂载可能在应用进程结束后继续存在。应用会在启动时清理遗留挂载，并启动 watchdog 尝试在进程意外退出后清理；仍请在拔出设备前正常卸载。

## 项目结构

~~~text
.
├── app/
│   └── src/
│       ├── main/
│       │   ├── java/io/github/make_the_snow_fall/snowvault/
│       │   │   ├── MainActivity.kt
│       │   │   ├── ui/              # Compose 界面、ViewModel、主题
│       │   │   ├── vc/              # 原生接口、卷会话、模型、容器存储
│       │   │   └── usb/             # USB BOT/SCSI、块设备、分区表
│       │   ├── cpp/                 # JNI、VeraCrypt 桥接、文件系统、Root 挂载
│       │   ├── assets/              # dmhelper 和 mountwatchdog.sh
│       │   └── res/                 # Android 资源
│       ├── test/                    # JVM 单元测试
│       └── androidTest/             # 设备端测试
├── patches/                         # VeraCrypt 上游源码的本地补丁
├── scripts/fetch_veracrypt.ps1      # 稀疏获取上游源码并应用补丁
├── gradle/                          # Gradle Wrapper 与版本目录
└── VERACRYPT_ANDROID_NOTES.md       # 移植与调试笔记
~~~

## 构建

### 环境要求

- Windows 和 PowerShell（源码准备脚本使用 PowerShell）。
- JDK 17–22，推荐 JDK 21；Gradle Wrapper 版本为 8.9。
- Android SDK Platform 34。
- Android NDK 27.0.12077973 和 CMake 3.22.1。
- Git；首次获取 VeraCrypt 上游源码时需要网络连接。

### 获取上游源码

在项目根目录运行：

~~~powershell
.\scripts\fetch_veracrypt.ps1
~~~

脚本会在 third_party/VeraCrypt 中创建浅层稀疏检出，并应用 patches/*.patch。该目录已加入 Git 忽略列表，不会提交到本仓库。

### 编译与安装

~~~powershell
.\gradlew.bat :app:assembleDebug --console=plain
adb devices -l
adb -s <serial> install -r app/build/outputs/apk/debug/app-arm64-v8a-debug.apk
~~~

构建会在 app/build/outputs/apk/debug/ 下分别生成 ARM64 真机和 x86_64 模拟器 APK。

运行 JVM 单元测试：

~~~powershell
.\gradlew.bat :app:testDebugUnitTest
~~~

## 当前限制

- SAF 直接打开要求文件提供方支持可随机访问的文件描述符；不支持随机访问的提供方需要先导入本地副本。读写模式还要求提供方允许写入；用户态只读设置会以只读方式打开。SAF 文档在应用内浏览，不能使用 Root 挂载。
- DocumentsProvider 仅暴露当前已解锁的用户态卷，关闭卷后入口会消失。浏览页按钮可打开系统 SAF 目录选择界面并定位到当前卷；小米自带文件管理器仍可能不显示第三方 provider。
- Root 挂载仅支持可由单个 dm-crypt 算法表示的卷，不支持多算法级联。
- Root 挂载为读写模式。
- NTFS 由内置 libntfs-3g 在用户态处理。Windows 休眠或异常断开后的卷会以只读方式打开；不支持 EFS 加密文件和写入压缩文件。
- 普通 USB 路径面向 USB Mass Storage BOT，不实现 UASP。
- Android 版本、设备内核、Root 管理器和 SELinux 配置可能影响 USB 与 Root 功能。

## 许可证与依赖

SnowVault 自有代码采用 [GNU 通用公共许可证第 3 版（GPLv3）](../LICENSE)。第三方代码保留各自的许可证和版权声明。

| 组件 | 用途 | 许可证与来源 |
| --- | --- | --- |
| VeraCrypt | 原生容器创建、解锁和加密扇区读写 | 构建会编译部分上游源码。各文件标明的 Apache-2.0 部分适用 Apache-2.0，标明继承自 TrueCrypt 的部分适用 TrueCrypt License 3.0。详见 [VeraCrypt 许可证](https://github.com/veracrypt/VeraCrypt/blob/master/License.txt)和各文件的许可声明。 |
| libntfs-3g | 应用内 NTFS 读写 | 上游库采用 GPL-2.0-or-later。随项目提供的源码和许可文件位于 [app/src/main/cpp/ntfs-3g](../app/src/main/cpp/ntfs-3g)。上游版本见 [NTFS 支持说明](NTFS_SUPPORT.zh-CN.md)。 |
| OTG Master | NTFS JNI 桥接和 Android 构建配置的改编来源 | [GPL-3.0-or-later](https://github.com/moylali/OTGMaster#license)。适配代码见 [NTFS 桥接](../app/src/main/cpp/ntfs/NtfsNative.cpp)。 |
| AndroidX、Jetpack Compose 和 Compose Material 3 | Android 集成和应用界面 | [Apache-2.0](https://github.com/androidx/androidx/blob/androidx-main/LICENSE.txt)。应用的直接依赖声明见 [app/build.gradle.kts](../app/build.gradle.kts)。 |
| dmhelper | 可选 Root 挂载所用的原生可执行文件 | 作为[预编译文件](../app/src/main/assets/dmhelper)随应用打包。本仓库尚未记录其源码和许可证。 |

APK 包含第三方代码。发布前需确认其中 VeraCrypt 代码和预编译辅助程序的再分发授权，并随版本提供对应源码、构建脚本及适用的许可证和版权声明。

## 上游源码与补丁

上游 VeraCrypt 源码由 scripts/fetch_veracrypt.ps1 获取，并保存在 Git 之外；Android 适配和性能相关的本地改动维护在 patches/。NTFS 驱动来源和许可说明见 [NTFS_SUPPORT.zh-CN.md](NTFS_SUPPORT.zh-CN.md)（[English](NTFS_SUPPORT.md)）。开发记录和诊断命令见 [VERACRYPT_ANDROID_NOTES.md](../VERACRYPT_ANDROID_NOTES.md)。
