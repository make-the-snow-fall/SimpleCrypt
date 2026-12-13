# VeraCrypt Android 移植开发笔记

> 记录 2026-12-08 这一轮排查的三个根因、诊断方法和性能数据。
> 后续再碰到密码学常量、性能或 USB 慢的问题，先翻这里。

---

## 一、项目现状

**目标**：把 VeraCrypt 官方源码移植到 Android，无需 root，支持容器文件和整盘加密 U 盘。

**架构**（三层）：

```
Kotlin UI (Jetpack Compose)
   ↓ JNI
libveracrypt.so
   ├─ VeraCrypt 官方源码（Volume / Crypto / Core）  ← 头解密、PBKDF2、XTS
   ├─ 自建 RawVolume 后端（绕开 File 非虚函数的限制）
   ├─ 自实现 FAT12/16/32（fat_fs.cpp，约 2000 行）
   └─ USB BOT + SCSI（Kotlin 侧）
```

**关键约束**：`File` 类方法全是非虚函数，无法继承替换 → 用自建 `RawVolume` 后端，只复用
`VolumeLayout` / `VolumeHeader` / `EncryptionAlgorithm`。

---

## 二、三个根因（按发现顺序）

### 根因 1：SHA-512 的 K 表有 4 个常量写错

**现象**：真机报 `SHA-512 self-test FAILED for 'empty'`，`got` 与 `expected` 完全不同。

**定位过程**：

1. 真机 `got` 值与「我的 K 表 + 正确算法」在 PC 上算出的结果**完全一致**
2. PC 用 Botan 的 K 表算出**期望值** ✓
3. VeraCrypt 自己的 `Sha2.c` K 表与 Botan **逐值 0 差异**

**错误值**（我凭记忆写的，不是从源码抄的）：

| 索引 | 错误 | 正确 |
|---|---|---|
| K[2] | `0xb5c0fbcfec9d5be4` | `0xb5c0fbcfec4d3b2f` |
| K[32] | `0x27b70a85d46a6f72` | `0x27b70a8546d22ffc` |
| K[51] | `0x34b0bcb5e9b6b400` | `0x34b0bcb5e19b48a8` |
| K[53] | `0x4ed8aa4a391c0d3b` | `0x4ed8aa4ae3418acb` |

**教训**：**密码学常量表绝不能凭记忆写**，必须从可信来源逐值核对。生成后用脚本 diff 一次。

**自检的价值**：这两个 bug 都被运行时自检拦住并自动降级到纯 C，没有造成密钥派生错误。
如果没自检，错误的头密钥会让**所有卷都打不开**。

### 根因 2：debug 构建完全没有优化（-O0）

**现象**：`sha512Hw=1`（自检通过、硬件路径确认在用），但单次 PBKDF2 要 11.6 秒，
而且比模拟器纯 C 还慢 2.8 倍。

**定位过程**：

1. 加日志确认 `transfunc = ArmSha512Transform`（硬件路径确实在用）—— 排除「没走硬件」
2. 在 `ArmSha512Transform` 内部加 `clock_gettime` 计时 → 单块压缩极慢
3. `llvm-objdump -d` 反汇编 → **4924 条指令，4481 条（91%）是 ldr/str**，栈帧 27 KB
4. 查 `compile_commands.json` → 只有 `-g`，**没有任何 `-O` 标志**（clang 默认 `-O0`）

**修复**：`app/src/main/cpp/CMakeLists.txt`

```cmake
target_compile_options(veracrypt PRIVATE
    -w -fno-strict-aliasing -fexceptions -frtti
    -O2          # ← AGP 的 debug 构建是 -O0，密码学代码会慢两个数量级
)
```

> 逐文件属性（如 `jitterentropy-base.c` 的 `-O0`）在 target 选项之后追加，仍然生效。

**效果**：

| 指标 | `-O0` | `-O2` |
|---|---|---|
| `sha512_compress_digest_armv82` 指令数 | 4924 | **590** |
| 内存操作占比 | 91% | **19.2%** |
| `init` | 10–24 ms | **2 ms** |
| 单块 SHA-512 | ~11500 ns | **218 ns** |
| 单次 PBKDF2（50 万次） | 11572 ms | **875 ms** |

**教训**：`sha512Hw=1` 这类标志位**只能证明路径被选中，不能证明它高效**。
必须实测目标函数耗时 + 看生成的机器码。

### 根因 3：FAT 表逐扇区读取

**现象**：U 盘打开后列目录很慢。

**定位过程**：`adb logcat -s VeraCrypt` 统计 SCSI 命令长度分布：

```
len=512    count=20441   ← FAT 表读取，每扇区一次 USB 命令
len=32768  count=2       ← header 读取
```

**根因**：`FatFs::LoadFatSector` 每次只读 1 个扇区。跟随簇链时每步一次 SCSI 命令，
20441 次 × 0.4 ms ≈ 8.2 秒。

**修复**：`app/src/main/cpp/fat_fs.cpp`

```cpp
const uint64_t kFatBlockSectors = 64;   // 一次读 64 个相邻扇区 = 一个 SCSI 命令

uint64_t blockStart = (sectorIndex / kFatBlockSectors) * kFatBlockSectors;
uint64_t blockCount = std::min (kFatBlockSectors, fatSectorCount_ - blockStart);
// 一次读 32 KB，拆成 64 个扇区进 LRU 缓存
```

LRU 淘汰改成 `while` 循环（原来一次只淘汰 1 个，现在要腾出 64 个位置）。

**效果**：

| 指标 | 优化前 | 优化后 |
|---|---|---|
| SCSI 命令总数 | 20446 | **327**（少 62 倍） |
| FAT 读取耗时 | 8.2 s | **1.86 s**（4.4 倍） |
| 打开 U 盘总耗时 | ≈ 11.5 s | **≈ 2.8 s** |

---

## 三、USB 路径的完整耗时构成

以 20:48 那次实测为例（设备冷启动）：

| 阶段 | 耗时 | 说明 |
|---|---|---|
| 第一个 32 KB header 读 | **2314.6 ms** | 设备冷启动唤醒延迟，硬件特性 |
| 第二个 32 KB header 读 | 7.4 ms | 设备已唤醒 |
| PBKDF2（50 万次 HMAC-SHA-512） | 1043 ms | 硬件加速已生效 |
| `open-usb` 小计 | **3367 ms** | |
| FAT 表读取（20441 次） | ≈ 8200 ms | 优化前 |
| **总计** | **≈ 11.5 s** | |

**几个已确认的事实**：

- `TC_VOLUME_HEADER_SIZE = 64 KB`（`Volumes.h`），V2 布局的 header 必须完整读 64 KB
  —— `VolumeHeader::Deserialize` 会校验 `header.Size() != EncryptedHeaderDataSize` 并抛异常，
  **无法只读前 512 字节**
- `GetAvailableLayouts` 的顺序是 **V2Normal → V1Normal → V2Hidden → SystemEncryption**，
  V2 排第一，所以**没有白跑 V1**，PBKDF2 只跑 1 次
- `RawVolume::Open` 传给 `Decrypt` 的 `kdf` 是空指针 → 串行试 6 个 KDF，
  SHA-512 排第一所以 1 次命中。若卷用 Argon2/Streebog，会白跑前面 5 个（可启动线程池并行）
- **设备冷启动 2.3 秒避不开**，但热启动（设备已唤醒）时 `open-usb` 只有 ~1 秒

---

## 四、诊断方法论（可复用）

### 1. 分层打点，逐层定位

```
init: 2 ms                                  ← nativeInit（RNG 启动 + 自检）
kdf HMAC-SHA-512: 1002 ms -> MATCH          ← 单个 KDF 的耗时（VolumeHeader::Decrypt）
open-usb: 1151 ms                           ← 整个 nativeOpenUsbVolume
scsi cmd=0x28 len=32768: cbw=0.8 data=3.2 csw=0.1 total=7.4 ms   ← BOT 三阶段
ArmSha512Transform: 218 ns/block over 200000 calls               ← 单块压缩
```

从粗到细：总耗时 → 阶段 → 单条命令 → 单个 block。

### 2. 先验证假设再改代码

- 怀疑 `transfunc` 没指向硬件 → 加日志确认（结果：指向了，是别的问题）
- 怀疑 KDF 串行白跑 → 数 `kdf` 日志行数（结果：只有 1 行，没白跑）
- 怀疑系统抢占 USB 接口 → 看每条 SCSI 命令的耗时（结果：0.4 ms，没抢占）

### 3. 用统计而不是单条样本

```powershell
# 命令长度分布
adb logcat -d -s VeraCrypt | Select-String 'scsi cmd=' |
  ForEach-Object { if ($_ -match 'len=(\d+)') { $matches[1] } } |
  Group-Object | Sort-Object { [int]$_.Name }
```

单看一条 0.4 ms 会误判「USB 没问题」，统计 20441 条才发现总量惊人。

### 4. 区分「操作跨度」和「性能问题」

32 秒的 4 KB 读看起来像瓶颈，但按秒分桶后发现有明显间隔（17.7 → 25.1 → 28.9 → 47.2），
是用户在浏览目录。密集段 64 ms 内完成几十次读，每次 < 1 ms，性能正常。

### 5. 反汇编验证编译器行为

```powershell
llvm-objdump -d app/build/intermediates/cxx/Debug/*/obj/arm64-v8a/libveracrypt.so |
  Select-String '<sha512_compress_digest_armv82>:' -Context 0,600
```

看指令混合（内存操作占比）、栈帧大小、关键硬件指令是否存在。

---

## 五、常用命令

### 抓日志

```powershell
$adb = "E:\androidSDK\platform-tools\adb.exe"
& $adb -s <serial> logcat -c                    # 清空
# ... 操作 ...
& $adb -s <serial> logcat -d -s VeraCrypt       # 只看 VeraCrypt tag
```

Android Studio 面板过滤：`tag:VeraCrypt` 或 `tag:VeraCrypt message:open-usb`

### 查编译标志

```powershell
Get-Content app\.cxx\Debug\*\arm64-v8a\compile_commands.json -Raw |
  ConvertFrom-Json | Where-Object { $_.file -match 'sha512' }
```

### 反汇编

```powershell
$bin = "E:\androidSDK\ndk\27.0.12077973\toolchains\llvm\prebuilt\windows-x86_64\bin"
& "$bin\llvm-objdump.exe" -d <so>
```

### 构建与安装

```powershell
.\gradlew.bat :app:assembleDebug --console=plain
& $adb -s <serial> install -r app\build\outputs\apk\debug\app-arm64-v8a-debug.apk
```

### 重新生成补丁

```powershell
cd third_party\VeraCrypt
$enc = New-Object System.Text.UTF8Encoding($false)
$diff = git --no-pager diff -- src/Crypto/ src/Volume/
$text = ($diff -join "`n"); if (-not $text.EndsWith("`n")) { $text += "`n" }
[System.IO.File]::WriteAllText("..\..\patches\000X.patch", $text, $enc)   # 必须 LF！
git apply --reverse --check "..\..\patches\000X.patch"                    # rc=0 表示已应用
```

> 用 `WriteAllText` + `-join "\n"`，不要用 `WriteAllLines`（Windows 会插 CRLF 导致 `git apply` 失败）。

---

## 六、补丁体系

| 补丁 | 内容 |
|---|---|
| `0001-android-disable-smartcard-keyfiles.patch` | `Keyfile.cpp` 里用 `#ifndef __ANDROID__` 包裹 PC/SC / EMV token |
| `0002-armv82-sha512-hardware.patch` | 新增 `sha512_armv82.c`（基于 Botan，BSD-2）+ `cpu.h`/`cpu.c`/`Sha2.c` 的 dispatch |
| `0003-kdf-timing-logcat.patch` | 诊断打点（`VolumeHeader.cpp` KDF 计时 + `Sha2.c` transform 选择/单块计时） |

`scripts/fetch_veracrypt.ps1` 负责稀疏克隆 + 幂等打补丁（正向 `git apply --check` 优先）。

---

## 七、待办 / 已知限制

### 诊断打点未清理

| 位置 | 内容 | 建议 |
|---|---|---|
| `vc_android_core.cpp` | `init: N ms` | 保留（成本几乎为零，能发现性能回归） |
| `vc_volume_jni.cpp` / `vc_usb_jni.cpp` | `open:` / `open-usb:` | 保留 |
| 补丁 0003：`VolumeHeader.cpp` | 每个 KDF 耗时 | 可删 |
| 补丁 0003：`Sha2.c` | 单块计时（PBKDF2 期间约 50 ms 开销） | 可删 |
| `UsbMassStorage.kt` | 每条 SCSI 命令分阶段计时（327 条日志太吵） | 改成只在 > 100 ms 时打印 |

### 性能

- **FAT 读取 1.86 秒已接近 USB 2.0 物理极限**（10.5 MB @ ~10 MB/s）。
  `MAX_TRANSFER` 4 KB → 64 KB 这一档实测无额外收益（1.80 → 1.86 秒），但无副作用，已保留
- 设备冷启动 2.3 秒是硬件特性，代码层面避不开
- PBKDF2 ~1 秒是 VeraCrypt 固有成本（50 万次迭代），已用硬件加速

### 功能

- 不支持 exFAT / NTFS 内部文件系统（`fat_fs.cpp` 只处理 FAT12/16/32）
- 无只读模式；无隐藏卷创建/保护 UI
- 扩展分区（MBR 0x05/0x0F/0x85）只列出不遍历
- 只支持 BOT（0x50），不支持 UASP（0x62）；只 LUN 0
- 外部容器支持通过 SAF 直接打开并在应用内浏览；文件提供方必须支持随机访问。非随机访问的文档需先导入本地副本，SAF 文档不支持 Root 挂载

### 可选优化方向

1. **启动 `EncryptionThreadPool`**：让 6 个 KDF 并行派生（现在串行）。对 SHA-512 卷无收益，
   但对 Argon2/Streebog 卷能从 ~10 秒降到 2–3 秒
2. **缓存每个设备上次成功的 KDF**：第二次打开直接指定 KDF，只跑 1 次
3. **第二档批量放大**：`MAX_SECTORS_PER_COMMAND` + `kFatBlockSectors` 一起放到 128
   （注意 C++ 侧 `UsbJniBlockDevice::Read` 的 `kMaxSectorsPerCommand` 也要同步改）
4. release 混淆 + 体积优化（现在 55.8 MB，`material-icons-extended` 占大头）

---

## 八、本轮修复的完整收益

| 场景 | 修复前 | 修复后 | 改善 |
|---|---|---|---|
| 打开容器文件 | 11581 ms | **875 ms** | 13 倍 |
| 打开加密 U 盘 | ≈ 11.5 s | **≈ 2.8 s**（冷启动 ~5 s） | 4 倍 |
| App 初始化 | 10–24 ms | **2 ms** | 5–12 倍 |
| SHA-512 单块 | ~11500 ns | **218 ns** | 53 倍 |
| SCSI 命令数（列目录） | 20446 | **327** | 62 倍 |
