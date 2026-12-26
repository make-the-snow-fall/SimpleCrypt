# SnowVault v0.2.0 · Public Preview

## Moving from SimpleCrypt

SimpleCrypt is now **SnowVault**. We changed the Android application ID from `com.simple.crypt` to `io.github.make_the_snow_fall.snowvault` to match the new project name and use a namespace tied to the GitHub owner. This change affects how Android identifies the app. Existing VeraCrypt containers keep their format.

**Keep SimpleCrypt installed until you have verified your files in SnowVault.** Android installs the two apps side by side and keeps their private storage separate. Uninstalling SimpleCrypt can delete containers stored only in its private directory.

- For a container already in shared storage or on USB, close it in SimpleCrypt first. In SnowVault, use **Open from Files** or the **Mount** tab.
- For a private local container, use your original encrypted file or a verified backup. If your only copy is inside SimpleCrypt and it has no whole-container export, keep the old app installed. Open the volume there and transfer its files to a new container using a trusted location. Exported individual files are plaintext. Verify the copies before removing the old app.

## Changes since v0.1.0

- **Containers** opens first, followed by **Mount** and **Settings**. The container list shows its local directory. Tap a file to open it, or use the overflow menu for other actions.
- Long-press a local container to rename it, export an encrypted copy, change its password, or confirm deletion. Password changes require a standard container with a backup header and enough space for a temporary copy. SnowVault checks both headers with the new password before replacing the original. Existing backups retain their previous password.
- Settings now groups system Files, language, and volume access above advanced diagnostics. You can request a home screen shortcut to Android Files. Xiaomi, Redmi, and POCO devices may prompt for additional permission.
- Root unmount failures keep a retry entry. Incomplete exports report an error. Failed mounts and first directory reads release the pending session. Native mounting stops when the volume device is missing.

## 简体中文

SimpleCrypt 现已更名为 **SnowVault**。包名从 `com.simple.crypt` 改为 `io.github.make_the_snow_fall.snowvault`，使应用标识与新项目名称及 GitHub 维护者的命名空间一致。已有 VeraCrypt 容器沿用原格式。

**请先保留旧版，确认数据迁移成功后再卸载。** Android 会将两者作为独立应用安装。卸载旧版可能会删除仅保存在旧版私有目录中的容器。

- 位于共享存储或 USB 上的容器，请先在旧版关闭，再通过新版的“从系统文件打开”或“挂载”访问。
- 旧版私有目录中的容器，优先使用原始加密文件或已验证的备份。如果仅剩旧版内的副本，且旧版无法导出整个容器，请先在旧版打开卷，通过可信位置将文件转入新容器。单独导出的文件是明文，请核对副本后再移除旧版。

### 相比 v0.1.0 的更新

- 默认进入“容器”页，底部依次为容器、挂载和设置。列表显示本地容器路径，文件可点按打开，更多操作收进菜单。
- 长按本地容器可重命名、导出完整加密副本、修改密码或确认删除。改密支持带备份卷头的普通容器，需要预留一份副本的空间。新版验证新密码能打开主卷头和备份卷头后才替换原文件，既有备份仍使用旧密码。
- 设置页将系统文件、语言和卷访问放在前面，高级诊断可展开。支持申请将系统文件管理器固定到桌面，小米、Redmi 和 POCO 设备可能需要额外授权。
- Root 卸载失败后保留重试入口，导出提前结束时提示错误，挂载或首次列目录失败后释放待打开的会话，原生层检测到设备为空时立即返回。

## Downloads / 下载

| APK | Device / 设备 |
| --- | --- |
| `app-arm64-v8a-release.apk` | Most modern Android phones and tablets / 大多数安卓手机和平板 |
| `app-x86_64-release.apk` | x86_64 devices and emulators / x86_64 设备和模拟器 |

Android 10+. GitHub tag `v0.2.0` · APK versionName `1.0` · versionCode `1`. Each APK has a matching `.sha256` file.

**Preview build.** Use test volumes and keep independent backups. Real-device coverage of NTFS writes, interrupted operations, and vendor launchers is limited.

**预览版，建议使用测试卷并保留独立备份。** NTFS 写入、异常中断和厂商桌面的真机验证范围有限。

[Source changes / 源码差异](https://github.com/make-the-snow-fall/SnowVault/compare/v0.1.0...v0.2.0) · [VeraCrypt source revision / 上游源码](https://github.com/veracrypt/VeraCrypt/tree/f38c80905e0adb484fb32cb9d188c07bbc10c2ad) · [Local patches / 本地补丁](https://github.com/make-the-snow-fall/SnowVault/tree/v0.2.0/patches)
