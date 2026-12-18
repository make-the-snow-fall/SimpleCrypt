# NTFS 支持说明

## 实现方式

应用内通过 vendored 的 libntfs-3g 处理 NTFS 文件系统。原生驱动通过自定义块设备回调读写 VeraCrypt 解密后的数据区，因此不需要 Android 内核挂载，也不需要 Root。启用 Root 挂载时，应用仍可改用设备内核的 NTFS 驱动。

该用户态块设备方案参考了 Android 开源应用 [OTG Master](https://github.com/moylali/OTGMaster)。本项目对其 NTFS JNI 桥接做了适配，使其使用 SimpleCrypt 的 VeraCrypt 会话和解密块设备。

## 源码与许可

NTFS-3G 源码及其许可文件位于 app/src/main/cpp/ntfs-3g。源码基于 OTG Master 上游说明记录的 Tuxera ntfs-3g 版本：提交 7f0f841fc52cf719106c5c93bafe465004e36816（版本号 2026.9.28）。Android 配置位于 app/src/main/cpp/ntfs/config.h，原生桥接位于 app/src/main/cpp/ntfs/NtfsNative.cpp。

libntfs-3g 使用 GPL-2.0-or-later；本项目使用 GPL-3.0。vendored 目录保留了上游 COPYING 文件；适配后的 JNI 桥接沿用 OTG Master 的 GPL-3.0-or-later 许可。

## 当前限制

- Windows 休眠或未安全弹出的 NTFS 卷会以只读方式打开；应用不会请求 NTFS-3G 自动恢复日志，以免丢弃 Windows 尚未应用的元数据。
- 不支持解密 EFS 加密文件。
- 可以读取 NTFS 压缩文件，但不支持写入压缩文件。
- 目前尚未在多种真实 NTFS 卷和设备扇区大小上完成验证。重要数据请保留独立备份。
