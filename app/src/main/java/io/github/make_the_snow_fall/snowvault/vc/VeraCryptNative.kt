package io.github.make_the_snow_fall.snowvault.vc

/**
 * Direct binding to libveracrypt.so.
 *
 * Every function is blocking and must be called from a background thread.
 * Failures are reported as [VcException].
 *
 * The native library is built from the upstream VeraCrypt sources in
 * third_party/VeraCrypt; see app/src/main/cpp/CMakeLists.txt for the exact
 * file list.
 */
object VeraCryptNative {

    init {
        System.loadLibrary("veracrypt")
    }

    // --- library ------------------------------------------------------------

    external fun nativeInit()
    external fun nativeSelfTest()
    external fun nativeGetVersion(): String

    /**
     * JSON describing which hardware crypto paths are actually in use, for
     * example {"aes":true,"sha256":true,"sha512":true,"sha512SelfTestFailed":false}.
     */
    external fun nativeGetAccelerationInfo(): String

    /**
     * Turns the key derivation thread pool on or off. With the pool running,
     * every candidate KDF is derived in parallel instead of one after another,
     * which only helps when the volume does not use the first KDF in the list.
     */
    external fun nativeSetParallelKeyDerivation(enabled: Boolean)

    /**
     * Turns the ARMv8.2 SHA-512 instructions on or off. They are disabled
     * automatically when the self test fails, so this is only an escape hatch
     * for devices that misbehave in ways the known vectors do not catch.
     */
    external fun nativeSetSha512Hardware(enabled: Boolean)

    /**
     * Refuses every write to an opened volume while enabled. Reading, listing
     * and exporting are unaffected.
     */
    external fun nativeSetVolumeReadOnly(readOnly: Boolean)

    /** True when a superuser binary is present and grants root to this process. */
    external fun nativeIsRootAvailable(): Boolean

    /**
     * Mounts a volume through dm-crypt and the kernel's own filesystem
     * drivers, which makes NTFS, ext4 and anything else the device supports
     * available. A container file is attached to a loop device first; a block
     * device is handed to dm-crypt directly. Returns a JSON object with the
     * loop device, the dm name and the mount point, all of which are needed to
     * unmount again.
     */
    external fun nativeRootMount(
        sourcePath: String,
        isBlockDevice: Boolean,
        password: ByteArray,
        pim: Int,
        mountPoint: String,
        helperPath: String
    ): String

    external fun nativeRootUnmount(loopDevice: String, dmName: String, mountPoint: String)

    /**
     * Binds a USB interface to usb-storage so the kernel creates a block device
     * for the stick, and returns the whole disk node such as /dev/block/sdd.
     * The app must not hold a USB permission while this is in effect.
     */
    external fun nativeBindUsbStorage(usbInterface: String): String

    /** Hands the interface back to usbfs so the app can claim the stick again. */
    external fun nativeUnbindUsbStorage(usbInterface: String)

    /**
     * Returns the partition on a disk that looks encrypted - high entropy and no
     * filesystem signature - or an empty string when nothing matches.
     */
    external fun nativeFindEncryptedPartition(disk: String): String

    /**
     * Returns the usb-storage interface of the stick with the given vendor and
     * product id, for example "2-1.4:1.0", or an empty string when no matching
     * device is plugged in. The sysfs attributes need root to read.
     */
    external fun nativeFindUsbStorageInterface(vendorId: Int, productId: Int): String

    /**
     * Undoes whatever a previous run left behind: a crash or a kill leaves the
     * mount, the dm device and the loop device in place, and the stick stays
     * bound to usb-storage, which locks the app's own USB path out.
     */
    external fun nativeCleanupStaleRootMounts()

    /**
     * Starts a detached root process that waits for this app to go away and then
     * tears the mounts down. The kernel keeps a dm-crypt mount alive on its own,
     * so a kill would otherwise leave the decrypted data reachable.
     */
    external fun nativeStartMountWatchdog(appPid: Int, scriptPath: String)
    external fun nativeGetAvailableCiphers(): String
    external fun nativeGetAvailableHashes(): String

    // --- volumes ------------------------------------------------------------

    external fun nativeOpenVolume(
        path: String,
        password: ByteArray,
        pim: Int,
        keyfiles: Array<String>,
        useBackupHeader: Boolean
    ): Long

    external fun nativeChangePassword(handle: Long, replacement: ByteArray, pim: Int)
    external fun nativeCloseVolume(handle: Long)
    external fun nativeGetVolumeInfo(handle: Long): String
    external fun nativeReadData(handle: Long, offset: Long, length: Int): ByteArray
    external fun nativeWriteData(handle: Long, offset: Long, data: ByteArray)
    external fun nativeFlushVolume(handle: Long)

    /**
     * Opens a volume through the raw block device backend instead of
     * VeraCrypt::Volume. Used for USB mass storage and by the tests.
     */
    external fun nativeOpenRawFileVolume(
        path: String,
        password: ByteArray,
        pim: Int,
        useBackupHeader: Boolean
    ): Long

    /** Opens a seekable file descriptor granted by the Storage Access Framework. */
    external fun nativeOpenFdVolume(
        fd: Int,
        sizeHint: Long,
        password: ByteArray,
        pim: Int,
        useBackupHeader: Boolean
    ): Long

    /**
     * Opens a volume stored on a USB mass storage device. [blockDevice] is a
     * io.github.make_the_snow_fall.snowvault.usb.UsbBlockDevice and stays owned by the native session,
     * which closes it when the volume is closed.
     */
    external fun nativeOpenUsbVolume(
        blockDevice: Any,
        password: ByteArray,
        pim: Int,
        useBackupHeader: Boolean
    ): Long

    // --- volume creation ----------------------------------------------------

    external fun nativeCreateVolume(
        path: String,
        sizeBytes: Long,
        password: ByteArray,
        pim: Int,
        cipher: String,
        hash: String,
        quick: Boolean
    ): Long

    external fun nativeCreateProgress(handle: Long): String
    external fun nativeCreateWait(handle: Long)
    external fun nativeCreateAbort(handle: Long)
    external fun nativeCreateRelease(handle: Long)

    // --- filesystem inside a volume ----------------------------------------

    external fun nativeFsMount(handle: Long): String
    external fun nativeFsUnmount(handle: Long)
    external fun nativeFsFlush(handle: Long)
    external fun nativeFsList(handle: Long, path: String): String
    external fun nativeFsStat(handle: Long, path: String): String
    external fun nativeFsRead(handle: Long, path: String, offset: Long, length: Int): ByteArray
    external fun nativeFsWrite(handle: Long, path: String, offset: Long, data: ByteArray)
    external fun nativeFsCreateFile(handle: Long, path: String)
    external fun nativeFsMkdir(handle: Long, path: String)
    external fun nativeFsDelete(handle: Long, path: String, recursive: Boolean)
    external fun nativeFsRename(handle: Long, from: String, to: String)
    external fun nativeFsTruncate(handle: Long, path: String, size: Long)
    external fun nativeFsFreeSpace(handle: Long): Long
}
