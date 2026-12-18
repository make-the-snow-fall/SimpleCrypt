# VeraCrypt native core for Android.
#
# Only the portable parts of the VeraCrypt source tree are compiled:
#   Crypto  - portable C implementations (no assembler, no wolfCrypt backend)
#   Common  - PBKDF2/HMAC, CRC, endian and GF helpers
#   Platform- the Unix flavour of the platform abstraction layer
#   Volume  - volume header parsing, key derivation, XTS sector encryption
#   Core    - volume creation and FAT formatting
#
# Everything that needs wxWidgets, FUSE, device-mapper, PC/SC smart cards or
# assembler is deliberately left out.

cmake_minimum_required(VERSION 3.22.1)
project(veracrypt-android LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

if(NOT DEFINED VERACRYPT_SRC_DIR)
    set(VERACRYPT_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party/VeraCrypt/src")
endif()
get_filename_component(VERACRYPT_SRC_DIR "${VERACRYPT_SRC_DIR}" ABSOLUTE)

if(NOT EXISTS "${VERACRYPT_SRC_DIR}/Volume/Volume.cpp")
    message(FATAL_ERROR
        "VeraCrypt sources not found at ${VERACRYPT_SRC_DIR}. "
        "Run scripts/fetch_veracrypt.ps1 first.")
endif()

message(STATUS "VeraCrypt sources: ${VERACRYPT_SRC_DIR}")

# ---------------------------------------------------------------------------
# VeraCrypt sources
# ---------------------------------------------------------------------------

set(VC_CRYPTO_SOURCES
    ${VERACRYPT_SRC_DIR}/Crypto/Aescrypt.c
    ${VERACRYPT_SRC_DIR}/Crypto/Aeskey.c
    ${VERACRYPT_SRC_DIR}/Crypto/Aestab.c
    ${VERACRYPT_SRC_DIR}/Crypto/Twofish.c
    ${VERACRYPT_SRC_DIR}/Crypto/SerpentFast.c
    ${VERACRYPT_SRC_DIR}/Crypto/SerpentFast_simd.cpp
    ${VERACRYPT_SRC_DIR}/Crypto/Camellia.c
    ${VERACRYPT_SRC_DIR}/Crypto/kuznyechik.c
    ${VERACRYPT_SRC_DIR}/Crypto/kuznyechik_simd.c
    ${VERACRYPT_SRC_DIR}/Crypto/Whirlpool.c
    ${VERACRYPT_SRC_DIR}/Crypto/Streebog.c
    ${VERACRYPT_SRC_DIR}/Crypto/Sha2.c
    ${VERACRYPT_SRC_DIR}/Crypto/blake2s.c
    ${VERACRYPT_SRC_DIR}/Crypto/cpu.c
    ${VERACRYPT_SRC_DIR}/Crypto/jitterentropy-base.c
    ${VERACRYPT_SRC_DIR}/Crypto/Argon2/src/argon2.c
    ${VERACRYPT_SRC_DIR}/Crypto/Argon2/src/core.c
    ${VERACRYPT_SRC_DIR}/Crypto/Argon2/src/ref.c
    ${VERACRYPT_SRC_DIR}/Crypto/Argon2/src/selftest.c
    ${VERACRYPT_SRC_DIR}/Crypto/Argon2/src/blake2/blake2b.c
)

set(VC_COMMON_SOURCES
    ${VERACRYPT_SRC_DIR}/Common/Pkcs5.c
    ${VERACRYPT_SRC_DIR}/Common/Crc.c
    ${VERACRYPT_SRC_DIR}/Common/Endian.c
    ${VERACRYPT_SRC_DIR}/Common/GfMul.c
)

# ARMv8 crypto extensions. These files are compiled with -march=armv8-a+crypto
# so that config.h enables CRYPTOPP_ARM_AES_AVAILABLE / CRYPTOPP_ARM_SHA2_AVAILABLE,
# but they are only ever reached through a runtime check (getauxval) in
# cpu.c, so devices without the extensions fall back to the portable C code.
set(VC_ARMV8_CRYPTO_SOURCES "")
if(ANDROID_ABI STREQUAL "arm64-v8a")
    set(VC_ARMV8_CRYPTO_SOURCES
        ${VERACRYPT_SRC_DIR}/Crypto/Aes_hw_armv8.c
        ${VERACRYPT_SRC_DIR}/Crypto/sha256_armv8.c
        ${VERACRYPT_SRC_DIR}/Crypto/sha512_armv82.c
    )

    set_source_files_properties(
        ${VERACRYPT_SRC_DIR}/Crypto/Aes_hw_armv8.c
        ${VERACRYPT_SRC_DIR}/Crypto/sha256_armv8.c
        PROPERTIES COMPILE_OPTIONS "-march=armv8-a+crypto")

    # SHA512H/SHA512H2/SHA512SU0/SHA512SU1 need ARMv8.2. Clang groups those
    # instructions under the "sha3" target feature, so +sha512 alone is not
    # enough to get the intrinsics.
    set_source_files_properties(
        ${VERACRYPT_SRC_DIR}/Crypto/sha512_armv82.c
        PROPERTIES COMPILE_OPTIONS "-march=armv8.2-a+crypto+sha3")
endif()

# x86_64 SIMD paths. These are plain C files using intrinsics, but each one
# needs its own -m flags, mirroring the per-object rules in Volume.make.
set(VC_X86_SIMD_SOURCES "")
if(ANDROID_ABI STREQUAL "x86_64" OR ANDROID_ABI STREQUAL "x86")
    set(VC_X86_SIMD_SOURCES
        ${VERACRYPT_SRC_DIR}/Crypto/Argon2/src/opt_sse2.c
        ${VERACRYPT_SRC_DIR}/Crypto/Argon2/src/opt_avx2.c
        ${VERACRYPT_SRC_DIR}/Crypto/blake2s_SSE2.c
        ${VERACRYPT_SRC_DIR}/Crypto/blake2s_SSSE3.c
        ${VERACRYPT_SRC_DIR}/Crypto/blake2s_SSE41.c
    )

    set_source_files_properties(
        ${VERACRYPT_SRC_DIR}/Crypto/Argon2/src/opt_sse2.c
        ${VERACRYPT_SRC_DIR}/Crypto/blake2s_SSE2.c
        PROPERTIES COMPILE_OPTIONS "-msse2")

    set_source_files_properties(
        ${VERACRYPT_SRC_DIR}/Crypto/blake2s_SSSE3.c
        PROPERTIES COMPILE_OPTIONS "-mssse3")

    set_source_files_properties(
        ${VERACRYPT_SRC_DIR}/Crypto/blake2s_SSE41.c
        PROPERTIES COMPILE_OPTIONS "-mssse3;-msse4.1")

    set_source_files_properties(
        ${VERACRYPT_SRC_DIR}/Crypto/Argon2/src/opt_avx2.c
        PROPERTIES COMPILE_OPTIONS "-mavx2")
endif()

set(VC_PLATFORM_SOURCES
    ${VERACRYPT_SRC_DIR}/Platform/Buffer.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Event.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Exception.cpp
    ${VERACRYPT_SRC_DIR}/Platform/FileCommon.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Memory.cpp
    ${VERACRYPT_SRC_DIR}/Platform/MemoryStream.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Serializable.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Serializer.cpp
    ${VERACRYPT_SRC_DIR}/Platform/SerializerFactory.cpp
    ${VERACRYPT_SRC_DIR}/Platform/StringConverter.cpp
    ${VERACRYPT_SRC_DIR}/Platform/TextReader.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/Directory.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/File.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/FilesystemPath.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/Mutex.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/Pipe.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/Poller.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/Process.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/SyncEvent.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/SystemException.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/SystemInfo.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/SystemLog.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/Thread.cpp
    ${VERACRYPT_SRC_DIR}/Platform/Unix/Time.cpp
)

set(VC_VOLUME_SOURCES
    ${VERACRYPT_SRC_DIR}/Volume/Cipher.cpp
    ${VERACRYPT_SRC_DIR}/Volume/EncryptionAlgorithm.cpp
    ${VERACRYPT_SRC_DIR}/Volume/EncryptionMode.cpp
    ${VERACRYPT_SRC_DIR}/Volume/EncryptionModeXTS.cpp
    ${VERACRYPT_SRC_DIR}/Volume/EncryptionTest.cpp
    ${VERACRYPT_SRC_DIR}/Volume/EncryptionThreadPool.cpp
    ${VERACRYPT_SRC_DIR}/Volume/Hash.cpp
    ${VERACRYPT_SRC_DIR}/Volume/Keyfile.cpp
    ${VERACRYPT_SRC_DIR}/Volume/Pkcs5Kdf.cpp
    ${VERACRYPT_SRC_DIR}/Volume/Volume.cpp
    ${VERACRYPT_SRC_DIR}/Volume/VolumeException.cpp
    ${VERACRYPT_SRC_DIR}/Volume/VolumeHeader.cpp
    ${VERACRYPT_SRC_DIR}/Volume/VolumeInfo.cpp
    ${VERACRYPT_SRC_DIR}/Volume/VolumeLayout.cpp
    ${VERACRYPT_SRC_DIR}/Volume/VolumePassword.cpp
    ${VERACRYPT_SRC_DIR}/Volume/VolumePasswordCache.cpp
)

set(VC_CORE_SOURCES
    ${VERACRYPT_SRC_DIR}/Core/CoreBase.cpp
    ${VERACRYPT_SRC_DIR}/Core/CoreException.cpp
    ${VERACRYPT_SRC_DIR}/Core/FatFormatter.cpp
    ${VERACRYPT_SRC_DIR}/Core/HostDevice.cpp
    ${VERACRYPT_SRC_DIR}/Core/MountOptions.cpp
    ${VERACRYPT_SRC_DIR}/Core/RandomNumberGenerator.cpp
    ${VERACRYPT_SRC_DIR}/Core/VolumeCreator.cpp
)

# ---------------------------------------------------------------------------
# Android glue
# ---------------------------------------------------------------------------

# libntfs-3g, used through a caller-supplied ntfs_device_operations block layer.
# Only the NTFS library and mkntfs formatter are built; FUSE and path-based Unix
# device I/O are not used by the app.
file(GLOB NTFS3G_SRCS "ntfs-3g/libntfs-3g/*.c")
set(MKNTFS_SRCS
    ntfs-3g/ntfsprogs/mkntfs.c
    ntfs-3g/ntfsprogs/sd.c
    ntfs-3g/ntfsprogs/utils.c
    ntfs-3g/ntfsprogs/attrdef.c
    ntfs-3g/ntfsprogs/boot.c
)
add_library(ntfs3g STATIC ${NTFS3G_SRCS} ${MKNTFS_SRCS})
target_compile_definitions(ntfs3g PRIVATE HAVE_CONFIG_H _FILE_OFFSET_BITS=64 OTG_MKNTFS_LIBRARY)
target_include_directories(ntfs3g PUBLIC ntfs-3g/include/ntfs-3g PRIVATE ntfs ntfs-3g/ntfsprogs)
set_source_files_properties(${MKNTFS_SRCS}
    PROPERTIES COMPILE_DEFINITIONS "HAVE_GETOPT_H;HAVE_LIBGEN_H")
target_compile_options(ntfs3g PRIVATE -w -Wno-address-of-packed-member -Wno-unused-but-set-variable)

add_library(ntfs-jni OBJECT ntfs/NtfsNative.cpp)
target_include_directories(ntfs-jni PRIVATE ntfs ntfs-3g/include/ntfs-3g)

set(VC_ANDROID_SOURCES
    vc_android_core.cpp
    vc_common.cpp
    vc_raw_volume.cpp
    vc_volume_jni.cpp
    vc_fs_jni.cpp
    vc_usb_jni.cpp
    fat_fs.cpp
    exfat_fs.cpp
    vc_root_mount.cpp
)

add_library(veracrypt SHARED
    ${VC_CRYPTO_SOURCES}
    ${VC_ARMV8_CRYPTO_SOURCES}
    ${VC_X86_SIMD_SOURCES}
    ${VC_COMMON_SOURCES}
    ${VC_PLATFORM_SOURCES}
    ${VC_VOLUME_SOURCES}
    ${VC_CORE_SOURCES}
    ${VC_ANDROID_SOURCES}
    $<TARGET_OBJECTS:ntfs-jni>
)

target_include_directories(veracrypt PRIVATE
    ${VERACRYPT_SRC_DIR}
    # Argon2's blake2b.h uses an angled include for argon2.h. This directory
    # only contains argon2.h, so it cannot shadow any system header.
    ${VERACRYPT_SRC_DIR}/Crypto/Argon2/include
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# The VeraCrypt sources include their own headers without a directory prefix
# ("Tcdefs.h", "Aes.h", ...). Those directories must be on the search path,
# but NOT as plain -I: src/Common contains endian.h, which would shadow the
# system <endian.h> that VeraCrypt's Common/endian.h relies on for BYTE_ORDER.
# -iquote is only consulted for "" includes, which is exactly what we need.
target_compile_options(veracrypt PRIVATE
    "-iquote${VERACRYPT_SRC_DIR}/Common"
    "-iquote${VERACRYPT_SRC_DIR}/Crypto"
    "-iquote${VERACRYPT_SRC_DIR}/Crypto/Argon2/include"
    "-iquote${VERACRYPT_SRC_DIR}/Crypto/Argon2/src"
    "-iquote${VERACRYPT_SRC_DIR}/PKCS11"
)

# TC_UNIX selects the Unix flavour of the platform layer and TC_LINUX enables
# the Linux ioctls in Platform/Unix/File.cpp. TC_LINUX also switches
# VolumeCreator to the mkfs-based formatters, which we never use: containers
# are always formatted with the built-in FAT formatter.
#
# O_LARGEFILE does not exist in bionic; off_t is already 64 bit on arm64.
target_compile_definitions(veracrypt PRIVATE
    TC_UNIX
    TC_LINUX
    O_LARGEFILE=0
    _FILE_OFFSET_BITS=64
    _LARGEFILE_SOURCE
    _LARGE_FILES
    ARGON2_NO_THREADS
)

target_compile_options(veracrypt PRIVATE
    -w
    -fno-strict-aliasing
    -fexceptions
    -frtti
    # AGP compiles debug builds with -O0, which leaves the crypto code roughly
    # two orders of magnitude slower: the generated SHA-512 routine spent 91% of
    # its instructions on stack traffic because every NEON value was spilled.
    # Optimise regardless of build type; -g is kept so debugging still works.
    # Per-file flags are appended after this, so jitterentropy's -O0 still wins.
    -O2
)

# Timing and diagnostic output goes to logcat only in debug builds, so a release
# build compiles every timing call away. Failure reports (a failed hardware
# self test) stay in every build, because that is a security-relevant event.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_compile_definitions(veracrypt PRIVATE VC_VERACRYPT_DIAGNOSTICS)
endif()

# x86_64 has no assembler-based sources in this build (they need yasm), so the
# assembly paths are switched off. The intrinsics-based SIMD code is kept: it
# is plain C and is selected at runtime.
if(NOT ANDROID_ABI STREQUAL "arm64-v8a")
    target_compile_definitions(veracrypt PRIVATE
        CRYPTOPP_DISABLE_ASM
        CRYPTOPP_DISABLE_AESNI
        CRYPTOPP_DISABLE_SHANI
    )
else()
    # Tells Sha2.c and cpu.c that the ARMv8.2 SHA-512 compression function is
    # available and that HWCAP2 should be consulted at runtime.
    target_compile_definitions(veracrypt PRIVATE VC_ARMV8_SHA512_INTRINSICS)
endif()

# The jitter entropy collector relies on timing noise and must not be
# optimised, otherwise the entropy estimate collapses.
set_source_files_properties(
    ${VERACRYPT_SRC_DIR}/Crypto/jitterentropy-base.c
    PROPERTIES COMPILE_OPTIONS "-O0")

target_link_libraries(veracrypt PRIVATE android log dl ntfs3g)
