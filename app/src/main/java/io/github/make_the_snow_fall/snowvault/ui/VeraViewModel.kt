package io.github.make_the_snow_fall.snowvault.ui

import android.app.Application
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import android.net.Uri
import android.util.Log
import android.webkit.MimeTypeMap
import androidx.core.content.ContextCompat
import androidx.core.content.FileProvider
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import io.github.make_the_snow_fall.snowvault.AppLanguageManager
import io.github.make_the_snow_fall.snowvault.R
import io.github.make_the_snow_fall.snowvault.storage.ActiveVolumeRegistry
import io.github.make_the_snow_fall.snowvault.usb.PartitionInfo
import io.github.make_the_snow_fall.snowvault.usb.PartitionTable
import io.github.make_the_snow_fall.snowvault.usb.UsbBlockDevice
import io.github.make_the_snow_fall.snowvault.usb.UsbMassStorage
import io.github.make_the_snow_fall.snowvault.vc.AccelerationInfo
import io.github.make_the_snow_fall.snowvault.vc.CipherOption
import io.github.make_the_snow_fall.snowvault.vc.ContainerStore
import io.github.make_the_snow_fall.snowvault.vc.CreateProgress
import io.github.make_the_snow_fall.snowvault.vc.FsEntry
import io.github.make_the_snow_fall.snowvault.vc.FsInfo
import io.github.make_the_snow_fall.snowvault.vc.HashOption
import io.github.make_the_snow_fall.snowvault.vc.VcException
import io.github.make_the_snow_fall.snowvault.vc.VeraCryptNative
import io.github.make_the_snow_fall.snowvault.vc.VeraCryptSession
import io.github.make_the_snow_fall.snowvault.vc.VolumeCreation
import io.github.make_the_snow_fall.snowvault.vc.VolumeInfo
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.EOFException
import java.io.File
import java.util.Locale

data class BrowserState(
    val path: String,
    val entries: List<FsEntry>,
    val volumeInfo: VolumeInfo,
    val fsInfo: FsInfo
)

data class CreationState(
    val name: String,
    val progress: CreateProgress
)

/**
 * A USB device whose mass storage interface is already claimed and whose
 * partition table has been read. The storage must not be reopened, otherwise
 * the system could grab the interface in between.
 */
data class UsbPending(
    val device: UsbDevice,
    val storage: UsbMassStorage,
    val partitions: List<PartitionInfo>,
    /** First-sector classification of each partition, index-aligned. */
    val verdicts: List<PartitionTable.PartitionVerdict>
)

data class RootMountInfo(
    val loopDevice: String,
    val dmName: String,
    val dmPath: String,
    val mountPoint: String,
    val sourcePath: String = "",
    val filesystemType: String = "",
    val usbInterface: String? = null,
    val label: String = "",
    val mountReleased: Boolean = false,
    val mappingReleased: Boolean = false
)

data class UiState(
    val containers: List<File> = emptyList(),
    val usbDevices: List<UsbDevice> = emptyList(),
    val usbPending: UsbPending? = null,
    val ciphers: List<CipherOption> = emptyList(),
    val hashes: List<HashOption> = emptyList(),
    val version: String = "",
    val acceleration: AccelerationInfo? = null,
    val parallelKdf: Boolean = false,
    val sha512Hardware: Boolean = true,
    val readOnly: Boolean = false,
    val rootAvailable: Boolean = false,
    val rootMount: Boolean = false,
    val rootMounts: List<RootMountInfo> = emptyList(),
    val activeRootMount: RootMountInfo? = null,
    val rootBrowsing: Boolean = false,
    val selfTestResult: String? = null,
    val busy: Boolean = false,
    val busyLabel: String = "",
    val message: String? = null,
    val browser: BrowserState? = null,
    val creation: CreationState? = null
)

class VeraViewModel(application: Application) : AndroidViewModel(application) {

    private val store = ContainerStore(application)
    private val prefs = application.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    private var session: VeraCryptSession? = null
    private var mountedFsInfo: FsInfo? = null
    private var creationJob: Job? = null

    private val _state = MutableStateFlow(UiState())
    val state: StateFlow<UiState> = _state.asStateFlow()

    init {
        ActiveVolumeRegistry.initialize(application)
        // A process kill can interrupt a password change before its finally block.
        synchronized(rekeyCleanup) {
            if (!rekeyCleanup.getAndSet(true)) {
                application.noBackupFilesDir.listFiles()?.filter {
                    it.name.startsWith("rekey-") && it.name.endsWith(".hc")
                }?.forEach { it.delete() }
            }
        }
        clearExportCache()
        installCrashCleanup()
        refresh()
        loadOptions()
        applyParallelKdf()
        applySha512Hardware()
        applyReadOnly()
        applyRootMount()
    }

    /**
     * Unmounts a root mount when the process dies from a Java exception. A kill
     * by the system leaves no chance to run anything, which is why the startup
     * cleanup exists as well; this only narrows the window for the cases where
     * the process is still alive.
     */
    private fun installCrashCleanup() {
        val previous = Thread.getDefaultUncaughtExceptionHandler()

        Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
            try {
                if (_state.value.rootMounts.isNotEmpty()) {
                    VeraCryptNative.nativeCleanupStaleRootMounts()
                }
            } catch (_: Throwable) {
                // The process is going down anyway; never mask the real cause.
            }

            previous?.uncaughtException(thread, throwable)
        }
    }

    // --- home ---------------------------------------------------------------

    /**
     * Applies the stored preference to the native thread pool. The pool is
     * process wide, so this runs once at start-up and whenever the user flips
     * the switch.
     */
    private fun applyParallelKdf() {
        val enabled = prefs.getBoolean(PREF_PARALLEL_KDF, false)
        _state.update { it.copy(parallelKdf = enabled) }

        viewModelScope.launch {
            try {
                withContext(Dispatchers.IO) {
                    VeraCryptNative.nativeInit()
                    VeraCryptNative.nativeSetParallelKeyDerivation(enabled)
                }
            } catch (e: Exception) {
                setMessage(describe(e))
            }
        }
    }

    fun setParallelKdf(enabled: Boolean) {
        prefs.edit().putBoolean(PREF_PARALLEL_KDF, enabled).apply()
        _state.update { it.copy(parallelKdf = enabled) }

        viewModelScope.launch {
            try {
                withContext(Dispatchers.IO) {
                    VeraCryptNative.nativeSetParallelKeyDerivation(enabled)
                }
            } catch (e: Exception) {
                setMessage(describe(e))
            }
        }
    }

    /**
     * Applies the stored SHA-512 preference. The native side drops its cached
     * transform, so the choice takes effect on the next key derivation.
     */
    private fun applySha512Hardware() {
        val enabled = prefs.getBoolean(PREF_SHA512_HARDWARE, true)
        _state.update { it.copy(sha512Hardware = enabled) }

        viewModelScope.launch {
            try {
                withContext(Dispatchers.IO) {
                    VeraCryptNative.nativeInit()
                    VeraCryptNative.nativeSetSha512Hardware(enabled)
                }
            } catch (e: Exception) {
                setMessage(describe(e))
            }
        }
    }

    fun setSha512Hardware(enabled: Boolean) {
        prefs.edit().putBoolean(PREF_SHA512_HARDWARE, enabled).apply()
        _state.update { it.copy(sha512Hardware = enabled) }

        viewModelScope.launch {
            try {
                withContext(Dispatchers.IO) {
                    VeraCryptNative.nativeSetSha512Hardware(enabled)
                }
            } catch (e: Exception) {
                setMessage(describe(e))
            }
        }
    }

    /**
     * Refuses every write to opened volumes. The native side enforces this at
     * the block device layer, so no write path of either filesystem can get
     * around it.
     */
    private fun applyReadOnly() {
        val enabled = prefs.getBoolean(PREF_READ_ONLY, false)
        _state.update { it.copy(readOnly = enabled) }

        VeraCryptNative.nativeSetVolumeReadOnly(enabled)
    }

    fun setReadOnly(enabled: Boolean) {
        prefs.edit().putBoolean(PREF_READ_ONLY, enabled).apply()
        _state.update { it.copy(readOnly = enabled) }

        VeraCryptNative.nativeSetVolumeReadOnly(enabled)
    }

    /**
     * Reads the stored preference and probes for root. The probe runs on a
     * background thread because it spawns su, which can block on a prompt.
     */
    private fun applyRootMount() {
        val enabled = prefs.getBoolean(PREF_ROOT_MOUNT, false)
        _state.update { it.copy(rootMount = enabled) }

        viewModelScope.launch {
            // Every restart undoes whatever a previous run left behind: a crash or
            // a kill leaves the mount, the dm device, the loop device and the
            // usb-storage binding in place. This runs before anything else can
            // open a volume, so a stale mount can never be mistaken for a live
            // one.
            try {
                withContext(Dispatchers.IO) {
                    VeraCryptNative.nativeCleanupStaleRootMounts()
                }
            } catch (e: Exception) {
                Log.w("VeraCrypt", "stale root mount cleanup failed", e)
            }

            val available = try {
                withContext(Dispatchers.IO) {
                    VeraCryptNative.nativeIsRootAvailable()
                }
            } catch (e: Exception) {
                false
            }

            _state.update { it.copy(rootAvailable = available) }
        }
    }

    fun setRootMount(enabled: Boolean) {
        prefs.edit().putBoolean(PREF_ROOT_MOUNT, enabled).apply()
        _state.update { it.copy(rootMount = enabled) }
    }

    /**
     * Copies the dm helper out of the APK so that su can run it. The ioctls
     * cannot be issued from the app itself: SELinux denies access to
     * /dev/device-mapper by device type, not by permission bits.
     */
    private fun ensureDmHelper(): String {
        val context = getApplication<Application>()
        val target = File(context.filesDir, "dmhelper")

        if (!target.exists() || target.length() == 0L) {
            context.assets.open("dmhelper").use { input ->
                target.outputStream().use { output -> input.copyTo(output) }
            }
            target.setExecutable(true)
        }

        return target.absolutePath
    }

    /**
     * Copies the watchdog script out of the APK and starts it against this
     * process. It has to run as a detached root process: the kernel keeps a
     * dm-crypt mount alive on its own, so only something that outlives the app
     * can undo a kill.
     */
    private fun startMountWatchdog() {
        try {
            val context = getApplication<Application>()
            val target = File(context.filesDir, "mountwatchdog.sh")

            context.assets.open("mountwatchdog.sh").use { input ->
                target.outputStream().use { output -> input.copyTo(output) }
            }
            target.setExecutable(true)

            VeraCryptNative.nativeStartMountWatchdog(
                android.os.Process.myPid(),
                target.absolutePath
            )
        } catch (e: Exception) {
            Log.w("VeraCrypt", "mount watchdog could not be started", e)
        }
    }

    /**
     * Mounts a volume through dm-crypt so the kernel handles the filesystem.
     * [isBlockDevice] selects between a container file, which needs a loop
     * device, and a block device such as a USB stick, which does not.
     */
    fun mountWithRoot(
        sourcePath: String,
        isBlockDevice: Boolean,
        password: CharArray,
        pim: Int
    ) {
        viewModelScope.launch {
            _state.update { it.copy(busy = true, busyLabel = localized(R.string.busy_mounting)) }

            try {
                val info = withContext(Dispatchers.IO) {
                    // The mount has to land somewhere a file manager can reach:
                    // the app's private directory is invisible to other apps.
                    val mountPoint = File(
                        "/sdcard/SnowVault/mounts/${System.currentTimeMillis()}"
                    )

                    val json = VeraCryptNative.nativeRootMount(
                        sourcePath,
                        isBlockDevice,
                        password.concatToString().toByteArray(),
                        pim,
                        mountPoint.absolutePath,
                        ensureDmHelper()
                    )

                    parseRootMountInfo(json).copy(sourcePath = sourcePath, label = File(sourcePath).name)
                }

                _state.update {
                    it.copy(rootMounts = it.rootMounts + info)
                }
                setMessage(localized(R.string.mounted_at, info.mountPoint))
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                _state.update { it.copy(busy = false, busyLabel = "") }
            }
        }
    }

    /**
     * Mounts with root and falls back to the user space path when that fails, so
     * a volume that dm-crypt cannot take (a cipher chain, a missing loop device)
     * still opens instead of leaving the user with an error.
     */
    private suspend fun mountWithRootOrFallback(
        sourcePath: String,
        isBlockDevice: Boolean,
        password: CharArray,
        pim: Int
    ): Boolean {
        val mountPoint = File("/sdcard/SnowVault/mounts/${System.currentTimeMillis()}")

        return try {
            val json = withContext(Dispatchers.IO) {
                VeraCryptNative.nativeRootMount(
                    sourcePath,
                    isBlockDevice,
                    password.concatToString().toByteArray(),
                    pim,
                    mountPoint.absolutePath,
                    ensureDmHelper()
                )
            }

            val info = parseRootMountInfo(json).copy(sourcePath = sourcePath, label = File(sourcePath).name)

            _state.update {
                it.copy(
                    rootMounts = it.rootMounts + info,
                    activeRootMount = info,
                    rootBrowsing = true,
                    browser = buildRootBrowserState(
                        File(info.mountPoint),
                        "/",
                        info.filesystemType.ifEmpty { "kernel" }
                    )
                )
            }

            setMessage(localized(R.string.root_mounted_at, info.mountPoint))
            withContext(Dispatchers.IO) { startMountWatchdog() }
            true
        } catch (e: Exception) {
            // The password is still intact here, so the caller can retry in user
            // space with it.
            setMessage(localized(R.string.root_mount_failed_fallback, describe(e)))
            false
        }
    }

    private fun buildRootBrowserState(
        mountPoint: File,
        path: String,
        filesystemType: String = "kernel"
    ): BrowserState {
        val dir = if (path == "/" || path.isEmpty()) mountPoint else File(mountPoint, path)

        val entries = (dir.listFiles() ?: emptyArray())
            .map { file ->
                FsEntry(
                    name = file.name,
                    isDirectory = file.isDirectory,
                    isReadOnly = !file.canWrite(),
                    isHidden = file.name.startsWith("."),
                    isSystem = false,
                    size = if (file.isDirectory) 0 else file.length(),
                    modified = file.lastModified() / 1000,
                    created = file.lastModified() / 1000
                )
            }
            .map { it to it.name.lowercase(Locale.ROOT) }
            .sortedWith(
                compareByDescending<Pair<FsEntry, String>> { it.first.isDirectory }
                    .thenBy { it.second }
            )
            .map { it.first }

        return BrowserState(
            path = path,
            entries = entries,
            volumeInfo = VolumeInfo(
                path = mountPoint.absolutePath,
                size = mountPoint.totalSpace,
                hostSize = mountPoint.totalSpace,
                encryptedSize = mountPoint.totalSpace,
                sectorSize = 512,
                type = "normal",
                cipher = "dm-crypt",
                kdf = "-",
                pim = 0,
                headerCreationTime = 0,
                volumeCreationTime = 0,
                masterKeyVulnerable = false,
                protection = "none",
                version = ""
            ),
            fsInfo = FsInfo(
                type = filesystemType,
                label = mountPoint.name,
                bytesPerSector = 512,
                sectorsPerCluster = 1,
                clusterSize = 512,
                totalClusters = mountPoint.totalSpace / 512,
                totalBytes = mountPoint.totalSpace,
                freeBytes = mountPoint.freeSpace
            )
        )
    }

    /**
     * Unmounts one of the mounts. Several volumes can be mounted at once, so the
     * caller has to say which one; unmounting everything would pull a drive out
     * from under a file manager that is still copying.
     */
    fun unmountRoot(info: RootMountInfo) {
        if (_state.value.busy) return
        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_unmounting))
            try {
                releaseRootMount(info.dmName)
                setMessage(localized(R.string.unmounted))
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                setBusy(false)
            }
        }
    }

    private suspend fun releaseRootMount(dmName: String) = withContext(NonCancellable) {
        val info = _state.value.rootMounts.firstOrNull { it.dmName == dmName }
            ?: return@withContext

        if (!info.mountReleased) {
            withContext(Dispatchers.IO) {
                VeraCryptNative.nativeRootUnmount("", "", info.mountPoint)
            }
            _state.update { state ->
                val wasBrowsing = state.activeRootMount?.dmName == dmName
                state.copy(
                    rootMounts = state.rootMounts.map {
                        if (it.dmName == dmName) it.copy(mountReleased = true) else it
                    },
                    activeRootMount = if (wasBrowsing) null else state.activeRootMount,
                    rootBrowsing = state.rootBrowsing && !wasBrowsing,
                    browser = if (wasBrowsing) null else state.browser
                )
            }
        }

        if (!info.mappingReleased) {
            withContext(Dispatchers.IO) {
                VeraCryptNative.nativeRootUnmount("", info.dmName, "")
            }
            _state.update { state ->
                state.copy(rootMounts = state.rootMounts.map {
                    if (it.dmName == dmName) it.copy(mappingReleased = true) else it
                })
            }
        }

        if (info.loopDevice.isNotEmpty()) {
            withContext(Dispatchers.IO) {
                VeraCryptNative.nativeRootUnmount(info.loopDevice, "", "")
            }
            _state.update { state ->
                state.copy(rootMounts = state.rootMounts.map {
                    if (it.dmName == dmName) it.copy(loopDevice = "") else it
                })
            }
        }

        info.usbInterface?.let { usbInterface ->
            withContext(Dispatchers.IO) {
                VeraCryptNative.nativeUnbindUsbStorage(usbInterface)
            }
        }
        _state.update { state ->
            state.copy(rootMounts = state.rootMounts.filterNot { it.dmName == dmName })
        }
    }

    /**
     * Mounts an encrypted USB stick through the kernel.
     *
     * Android binds a stick to usbfs so an app can claim it, which keeps the
     * kernel from creating a block device. Binding the interface to usb-storage
     * instead gives dm-crypt something to work with, so this path must not hold
     * a USB permission while it runs.
     */
    fun mountUsbWithRoot(usbInterface: String, password: CharArray, pim: Int) {
        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_binding_usb))

            try {
                val disk = withContext(Dispatchers.IO) {
                    VeraCryptNative.nativeBindUsbStorage(usbInterface)
                }
                Log.i("VeraCrypt", "root usb: bound $usbInterface -> $disk")

                val partition = withContext(Dispatchers.IO) {
                    VeraCryptNative.nativeFindEncryptedPartition(disk)
                }
                Log.i("VeraCrypt", "root usb: encrypted partition on $disk -> '$partition'")

                if (partition.isEmpty()) {
                    setMessage(localized(R.string.encrypted_partition_missing, disk))
                    withContext(Dispatchers.IO) {
                        VeraCryptNative.nativeUnbindUsbStorage(usbInterface)
                    }
                    return@launch
                }

                Log.i("VeraCrypt", "root usb: mounting $partition")

                val info = withContext(Dispatchers.IO) {
                    val mountPoint = File(
                        "/sdcard/SnowVault/mounts/${System.currentTimeMillis()}"
                    )

                    val json = VeraCryptNative.nativeRootMount(
                        partition,
                        true,
                        password.concatToString().toByteArray(),
                        pim,
                        mountPoint.absolutePath,
                        ensureDmHelper()
                    )

                    parseRootMountInfo(json)
                }

                Log.i("VeraCrypt", "root usb: mounted at ${info.mountPoint}")

                // The kernel would keep this mount alive after a kill, so a
                // detached watcher is started to tear it down.
                withContext(Dispatchers.IO) { startMountWatchdog() }

                _state.update {
                    it.copy(
                        rootMounts = it.rootMounts + info.copy(
                            usbInterface = usbInterface,
                            label = localized(R.string.usb_disk_label)
                        )
                    )
                }

                setMessage(localized(R.string.mounted_file_manager, info.mountPoint))
            } catch (e: Exception) {
                Log.e("VeraCrypt", "root usb failed: ${e.message}", e)
                setMessage(describe(e))
                // Leaving the interface bound would keep the stick away from the
                // app's normal path.
                try {
                    withContext(Dispatchers.IO) {
                        VeraCryptNative.nativeUnbindUsbStorage(usbInterface)
                    }
                } catch (_: Exception) {
                    // Nothing useful can be done while tearing down.
                }
            } finally {
                password.fill('\u0000')
                setBusy(false)
            }
        }
    }

    private fun parseRootMountInfo(json: String): RootMountInfo {
        val obj = org.json.JSONObject(json)

        return RootMountInfo(
            loopDevice = obj.optString("loopDevice", ""),
            dmName = obj.optString("dmName", ""),
            dmPath = obj.optString("dmPath", ""),
            mountPoint = obj.optString("mountPoint", ""),
            filesystemType = obj.optString("filesystemType", "")
        )
    }

    fun refresh() {
        _state.update { it.copy(containers = store.list()) }
    }

    private fun loadOptions() {
        viewModelScope.launch {
            try {
                val ciphers = withContext(Dispatchers.IO) {
                    VeraCryptNative.nativeInit()
                    CipherOption.listFromJson(VeraCryptNative.nativeGetAvailableCiphers())
                }
                val hashes = withContext(Dispatchers.IO) {
                    HashOption.listFromJson(VeraCryptNative.nativeGetAvailableHashes())
                }
                val version = withContext(Dispatchers.IO) { VeraCryptNative.nativeGetVersion() }
                val acceleration = withContext(Dispatchers.IO) {
                    AccelerationInfo.fromJson(VeraCryptNative.nativeGetAccelerationInfo())
                }

                _state.update {
                    it.copy(
                        ciphers = ciphers,
                        hashes = hashes,
                        version = version,
                        acceleration = acceleration
                    )
                }
            } catch (e: Exception) {
                setMessage(describe(e))
            }
        }
    }

    fun runSelfTest() {
        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_self_test))
            try {
                withContext(Dispatchers.IO) { VeraCryptNative.nativeSelfTest() }
                _state.update { it.copy(selfTestResult = localized(R.string.self_test_passed)) }
            } catch (e: Exception) {
                _state.update { it.copy(selfTestResult = localized(R.string.self_test_failed, describe(e))) }
            } finally {
                setBusy(false)
            }
        }
    }

    val containerDirectory: File get() = store.directory

    private fun manageContainer(file: File, label: Int, action: () -> String) {
        if (_state.value.busy) return
        if (_state.value.rootMounts.any { it.sourcePath == file.absolutePath } ||
            session?.path == file.absolutePath) {
            setMessage(localized(R.string.unmount_first))
            return
        }
        setBusy(true, localized(label))
        viewModelScope.launch {
            try {
                val result = withContext(Dispatchers.IO) {
                    check(file.parentFile == store.directory && file.isFile)
                    action()
                }
                setMessage(result)
            } catch (e: VcException) {
                setMessage(describe(e))
            } catch (e: kotlinx.coroutines.CancellationException) {
                throw e
            } catch (_: Exception) {
                setMessage(localized(R.string.manage_failed))
            } finally {
                refresh()
                setBusy(false)
            }
        }
    }

    fun renameContainer(file: File, name: String) = manageContainer(file, R.string.rename) {
        val target = store.fileFor(name)
        if (name.isBlank() || name == "." || name == ".." ||
            name.any { it == '/' || it == '\\' || it.isISOControl() } || target.exists()) {
            localized(R.string.bad_container_name)
        } else {
            java.nio.file.Files.move(file.toPath(), target.toPath())
            localized(R.string.renamed, name)
        }
    }

    fun exportContainer(file: File, uri: Uri) = manageContainer(file, R.string.export_container) {
        val resolver = getApplication<Application>().contentResolver
        file.inputStream().use { input ->
            checkNotNull(resolver.openOutputStream(uri, "wt")).use { output ->
                check(input.copyTo(output, 128 * 1024) == file.length())
            }
        }
        localized(R.string.file_exported, file.name)
    }

    fun changeContainerPassword(file: File, current: String, replacement: String, pim: Int) =
        manageContainer(file, R.string.change_password) {
            val oldBytes = current.toByteArray()
            val newBytes = replacement.toByteArray()
            try {
                // Work on a private copy so a failed header write leaves the original intact.
                val tempDir = getApplication<Application>().noBackupFilesDir
                val copy = File.createTempFile("rekey-", ".hc", tempDir)
                try {
                    file.inputStream().use { input ->
                        copy.outputStream().use { output ->
                            check(input.copyTo(output, 128 * 1024) == file.length())
                            output.fd.sync()
                        }
                    }
                    VeraCryptSession.open(copy.absolutePath, oldBytes, pim).use { opened ->
                        opened.changePassword(newBytes, pim)
                    }
                    for (backup in listOf(false, true)) {
                        VeraCryptSession.open(copy.absolutePath, newBytes, pim, useBackupHeader = backup).use {
                            check(it.info.size > 0)
                        }
                    }
                    java.nio.file.Files.move(
                        copy.toPath(), file.toPath(),
                        java.nio.file.StandardCopyOption.ATOMIC_MOVE,
                        java.nio.file.StandardCopyOption.REPLACE_EXISTING
                    )
                } finally {
                    copy.delete()
                }
            } finally {
                oldBytes.fill(0)
                newBytes.fill(0)
            }
            localized(R.string.password_changed)
        }

    fun deleteContainer(file: File) = manageContainer(file, R.string.delete) {
        check(store.delete(file))
        localized(R.string.deleted_container, file.name)
    }

    fun importContainer(uri: Uri) {
        val resolver = getApplication<Application>().contentResolver

        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_importing_container))
            try {
                val name = withContext(Dispatchers.IO) {
                    val displayName = queryDisplayName(uri) ?: "imported.hc"
                    val target = store.fileFor(store.uniqueName(displayName))

                    resolver.openInputStream(uri).use { input ->
                        requireNotNull(input) { localized(R.string.error_read_selected_file) }
                        target.outputStream().use { output -> input.copyTo(output) }
                    }

                    target
                }

                refresh()
                setMessage(localized(R.string.container_imported, name.name))
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                setBusy(false)
            }
        }
    }

    // --- USB mass storage ----------------------------------------------------

    fun scanUsbDevices() {
        val devices = UsbMassStorage.listDevices(getApplication())
        _state.update { it.copy(usbDevices = devices) }

        if (devices.isEmpty()) {
            setMessage(localized(R.string.usb_storage_not_found))
        }
    }

    /** Claims the mass storage interface and reads the partition table. */
    fun onUsbDeviceClicked(device: UsbDevice) {
        val context = getApplication<Application>()
        val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager

        if (!manager.hasPermission(device)) {
            requestUsbPermission(device) { granted ->
                if (granted) {
                    onUsbDeviceClicked(device)
                } else {
                    setMessage(localized(R.string.usb_access_denied))
                }
            }
            return
        }

        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_reading_partition_table))
            try {
                val pending = withContext(Dispatchers.IO) {
                    val storage = UsbMassStorage.open(context, device)

                    val partitions = try {
                        PartitionTable.read(storage)
                    } catch (e: Exception) {
                        runCatching { storage.close() }
                        throw e
                    }

                    // Read the first sector of each partition so the picker can
                    // tell a plaintext filesystem apart from something that
                    // could be an encrypted volume. A partition that cannot be
                    // read still gets an entry, otherwise the two lists would
                    // fall out of alignment.
                    val verdicts = partitions.map { partition ->
                        runCatching {
                            PartitionTable.classify(
                                storage.readSectors(partition.startLba, 1)
                            )
                        }.getOrElse {
                            PartitionTable.PartitionVerdict(
                                PartitionTable.PartitionContent.Unknown,
                                0.0,
                                ""
                            )
                        }
                    }

                    UsbPending(device, storage, partitions, verdicts)
                }

                pendingUsb = pending
                _state.update { it.copy(usbPending = pending) }
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                setBusy(false)
            }
        }
    }

    fun cancelUsb() {
        val pending = pendingUsb ?: return
        pendingUsb = null
        _state.update { it.copy(usbPending = null) }

        viewModelScope.launch {
            withContext(Dispatchers.IO) { runCatching { pending.storage.close() } }
        }
    }

    /**
     * Opens [partition], or the whole device when it is null. Ownership of the
     * USB storage moves to the native session on success.
     */
    fun openUsbPartition(
        partition: PartitionInfo?,
        password: CharArray,
        pim: Int,
        useBackupHeader: Boolean
    ) {
        val readOnly = _state.value.readOnly
        val pending = pendingUsb

        if (pending == null) {
            password.fill('\u0000')
            setMessage(localized(R.string.usb_device_disconnected))
            return
        }

        pendingUsb = null
        _state.update { it.copy(usbPending = null) }

        // With root the stick is handed to the kernel instead, which means the
        // interface has to be taken away from usbfs first. Holding a USB
        // permission at that point would keep the kernel from ever creating a
        // block device, so this path runs before any permission is requested.
        if (_state.value.rootMount && _state.value.rootAvailable) {
            viewModelScope.launch {
                val usbInterface = try {
                    withContext(Dispatchers.IO) {
                        VeraCryptNative.nativeFindUsbStorageInterface(
                            pending.device.vendorId,
                            pending.device.productId
                        )
                    }
                } catch (e: Exception) {
                    Log.e("VeraCrypt", "root usb: interface lookup failed", e)
                    setMessage(describe(e))
                    password.fill('\u0000')
                    return@launch
                }

                Log.i(
                    "VeraCrypt",
                    "root usb: vendor=${pending.device.vendorId} " +
                        "product=${pending.device.productId} -> '$usbInterface'"
                )

                if (usbInterface.isEmpty()) {
                    setMessage(localized(R.string.usb_kernel_interface_missing))
                    password.fill('\u0000')
                    return@launch
                }

                mountUsbWithRoot(usbInterface, password, pim)
            }
            return
        }

        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_opening_usb))
            var usbOwnedBySession = false
            try {
                openUserSpaceVolume(
                    readOnly,
                    label = { pending.device.productName ?: pending.device.deviceName }
                ) {
                    val blockDevice = if (partition == null) {
                        UsbBlockDevice(pending.storage)
                    } else {
                        UsbBlockDevice(pending.storage, partition.startLba, partition.sectorCount)
                    }
                    VeraCryptSession.openUsb(blockDevice, password, pim, useBackupHeader, readOnly)
                        .also { usbOwnedBySession = true }
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                if (!usbOwnedBySession) {
                    withContext(Dispatchers.IO + NonCancellable) {
                        runCatching { pending.storage.close() }
                    }
                }
                password.fill('\u0000')
                setBusy(false)
            }
        }
    }

    private var pendingUsb: UsbPending? = null

    private fun requestUsbPermission(device: UsbDevice, onResult: (Boolean) -> Unit) {
        val context = getApplication<Application>()
        val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager
        val action = context.packageName + ".USB_PERMISSION"

        val receiver = object : BroadcastReceiver() {
            override fun onReceive(ctx: Context?, intent: Intent?) {
                runCatching { context.unregisterReceiver(this) }

                val granted = intent?.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false) == true
                onResult(granted)
            }
        }

        ContextCompat.registerReceiver(
            context,
            receiver,
            IntentFilter(action),
            ContextCompat.RECEIVER_NOT_EXPORTED
        )

        val pendingIntent = PendingIntent.getBroadcast(
            context,
            0,
            Intent(action).setPackage(context.packageName),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_MUTABLE
        )

        manager.requestPermission(device, pendingIntent)
    }

    // --- volume creation ----------------------------------------------------

    fun createContainer(
        name: String,
        sizeMegabytes: Long,
        password: CharArray,
        pim: Int,
        cipher: String,
        hash: String,
        quick: Boolean
    ) {
        if (creationJob?.isActive == true) return

        val sizeBytes = sizeMegabytes * 1024L * 1024L

        creationJob = viewModelScope.launch {
            setBusy(true, localized(R.string.busy_creating_container))

            val target = store.fileFor(store.uniqueName(if (name.contains('.')) name else "$name.hc"))

            try {
                val creation = withContext(Dispatchers.IO) {
                    VolumeCreation.start(
                        path = target.absolutePath,
                        sizeBytes = sizeBytes,
                        password = password,
                        pim = pim,
                        cipher = cipher,
                        hash = hash,
                        quick = quick
                    )
                }

                try {
                    while (true) {
                        val progress = withContext(Dispatchers.IO) { creation.progress() }

                        _state.update {
                            it.copy(creation = CreationState(target.name, progress))
                        }

                        if (progress.finished) break

                        delay(200)
                    }

                    withContext(Dispatchers.IO) { creation.await() }

                    refresh()
                    setMessage(localized(R.string.container_created, target.name))
                } finally {
                    withContext(Dispatchers.IO) { creation.close() }
                }
            } catch (e: Exception) {
                withContext(Dispatchers.IO) { target.delete() }
                setMessage(describe(e))
            } finally {
                password.fill('\u0000')
                _state.update { it.copy(creation = null) }
                setBusy(false)
            }
        }
    }

    fun abortCreation() {
        creationJob?.cancel()
    }

    // --- opening ------------------------------------------------------------

    fun openContainer(file: File, password: CharArray, pim: Int, useBackupHeader: Boolean) {
        val readOnly = _state.value.readOnly
        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_opening_container))
            try {
                if (_state.value.rootMount && _state.value.rootAvailable) {
                    val mounted = mountWithRootOrFallback(
                        file.absolutePath, false, password, pim
                    )

                    // The password is only cleared once the fallback has had its
                    // chance to use it.
                    if (mounted) {
                        password.fill('\u0000')
                        return@launch
                    }
                }

                openUserSpaceVolume(readOnly, label = { file.name }) {
                    VeraCryptSession.open(file.absolutePath, password, pim, useBackupHeader = useBackupHeader, readOnly = readOnly)
                }
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                password.fill('\u0000')
                setBusy(false)
            }
        }
    }

    fun openSafContainer(uri: Uri, password: CharArray, pim: Int, useBackupHeader: Boolean) {
        val readOnly = _state.value.readOnly
        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_opening_saf_container))
            try {
                openUserSpaceVolume(readOnly, label = { queryDisplayName(uri) ?: "SAF volume" }) {
                    val resolver = getApplication<Application>().contentResolver
                    val mode = if (readOnly) "r" else "rw"
                    val descriptor = resolver.openFileDescriptor(uri, mode)
                        ?: throw IllegalStateException(localized(R.string.error_open_selected_document))

                    descriptor.use { pfd ->
                        val sizeHint = queryDocumentSize(uri) ?: pfd.statSize
                        VeraCryptSession.openSafDocument(
                            fd = pfd.fd,
                            sizeHint = sizeHint.coerceAtLeast(0L),
                            uri = uri.toString(),
                            password = password,
                            pim = pim,
                            useBackupHeader = useBackupHeader,
                            readOnly = readOnly
                        )
                    }
                }
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                password.fill('\u0000')
                setBusy(false)
            }
        }
    }

    private suspend fun openUserSpaceVolume(
        readOnly: Boolean,
        label: () -> String,
        open: () -> VeraCryptSession
    ) {
        var candidate: VeraCryptSession? = null
        try {
            val browser = withContext(Dispatchers.IO) {
                val opened = open()
                candidate = opened
                buildBrowserState(opened, "/", opened.mount())
            }
            val volumeLabel = withContext(Dispatchers.IO) { label() }
            closeSessionQuietly()

            val opened = checkNotNull(candidate)
            ActiveVolumeRegistry.publish(
                getApplication(), opened, volumeLabel, readOnly || browser.fsInfo.readOnly
            )
            session = opened
            mountedFsInfo = browser.fsInfo
            candidate = null
            _state.update { it.copy(browser = browser, rootBrowsing = false, activeRootMount = null) }
        } finally {
            candidate?.let { opened ->
                withContext(Dispatchers.IO + NonCancellable) {
                    runCatching { opened.close() }
                }
            }
        }
    }

    fun activeDocumentsTreeUri(): Uri? = ActiveVolumeRegistry.activeTreeUri()

    fun closeSession() {
        if (_state.value.busy) return
        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_unmounting))
            try {
                closeSessionQuietly()
                if (!_state.value.rootBrowsing) {
                    _state.update { it.copy(browser = null) }
                }
                for (mount in _state.value.rootMounts) {
                    releaseRootMount(mount.dmName)
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                setBusy(false)
            }
        }
    }

    private suspend fun closeSessionQuietly() {
        val current = session ?: return
        session = null
        mountedFsInfo = null
        withContext(Dispatchers.IO + NonCancellable) {
            try {
                if (ActiveVolumeRegistry.retire(current)) current.close()
            } catch (_: Exception) {
                // Nothing useful can be done while tearing down.
            }

            // The exported plaintext copies belong to this volume; nothing should
            // be able to read them once it is closed.
            clearExportCache()
        }
    }

    // --- browsing -----------------------------------------------------------

    fun navigate(path: String) {
        // A root mounted volume is browsed through the kernel's own filesystem,
        // so no session handle is involved.
        val rootInfo = _state.value.activeRootMount

        if (_state.value.rootBrowsing && rootInfo != null) {
            viewModelScope.launch {
                setBusy(true, localized(R.string.busy_reading_directory))
                try {
                    val browser = withContext(Dispatchers.IO) {
                        buildRootBrowserState(
                File(rootInfo.mountPoint),
                path,
                rootInfo.filesystemType.ifEmpty { "kernel" }
            )
                    }
                    _state.update { it.copy(browser = browser) }
                } catch (e: Exception) {
                    setMessage(describe(e))
                } finally {
                    setBusy(false)
                }
            }
            return
        }

        val current = session ?: return

        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_reading_directory))
            try {
                val fsInfo = mountedFsInfo ?: withContext(Dispatchers.IO) { current.mount() }
                val browser = withContext(Dispatchers.IO) { buildBrowserState(current, path, fsInfo) }
                _state.update { it.copy(browser = browser) }
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                setBusy(false)
            }
        }
    }

    fun navigateUp() {
        val current = _state.value.browser?.path ?: return
        if (current == "/" || current.isEmpty()) return

        val parent = current.trimEnd('/').substringBeforeLast('/', "")
        navigate(if (parent.isEmpty()) "/" else parent)
    }

    fun refreshDirectory() {
        navigate(_state.value.browser?.path ?: "/")
    }

    fun createDirectory(name: String) {
        if (_state.value.rootBrowsing) {
            setMessage(localized(R.string.root_edit_file_manager_only))
            return
        }

        val current = session ?: return
        val base = _state.value.browser?.path ?: "/"

        runFsOperation(localized(R.string.busy_creating_directory)) {
            current.mkdir(joinPath(base, name))
        }
    }

    fun deleteEntry(entry: FsEntry) {
        if (_state.value.rootBrowsing) {
            setMessage(localized(R.string.root_edit_file_manager_only))
            return
        }

        val current = session ?: return
        val base = _state.value.browser?.path ?: "/"

        runFsOperation(localized(R.string.busy_deleting)) {
            current.delete(joinPath(base, entry.name), entry.isDirectory)
        }
    }

    fun renameEntry(entry: FsEntry, newName: String) {
        if (_state.value.rootBrowsing) {
            setMessage(localized(R.string.root_edit_file_manager_only))
            return
        }

        val current = session ?: return
        val base = _state.value.browser?.path ?: "/"

        runFsOperation(localized(R.string.busy_renaming)) {
            current.rename(joinPath(base, entry.name), joinPath(base, newName))
        }
    }

    fun importFile(uri: Uri) {
        if (_state.value.rootBrowsing) {
            setMessage(localized(R.string.root_edit_file_manager_only))
            return
        }

        val current = session ?: return
        val base = _state.value.browser?.path ?: "/"
        val resolver = getApplication<Application>().contentResolver

        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_importing_file))
            try {
                val name = withContext(Dispatchers.IO) {
                    val displayName = queryDisplayName(uri) ?: "imported.bin"

                    resolver.openInputStream(uri).use { input ->
                        requireNotNull(input) { localized(R.string.error_read_selected_file) }
                        current.importStream(joinPath(base, displayName), input)
                    }

                    displayName
                }

                refreshDirectory()
                setMessage(localized(R.string.file_imported, name))
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                setBusy(false)
            }
        }
    }

    fun exportFile(entry: FsEntry, uri: Uri) {
        // A root mounted volume is read through the kernel, so the file is
        // already plaintext on disk and can be copied straight out.
        val rootInfo = _state.value.activeRootMount

        if (_state.value.rootBrowsing && rootInfo != null) {
            val base = _state.value.browser?.path ?: "/"
            val source = File(rootInfo.mountPoint, joinPath(base, entry.name))

            viewModelScope.launch {
                setBusy(true, localized(R.string.busy_exporting))
                try {
                    withContext(Dispatchers.IO) {
                        val resolver = getApplication<Application>().contentResolver

                        val expectedSize = source.length()
                        resolver.openOutputStream(uri, "wt")?.use { output ->
                            val copied = source.inputStream().use { input -> input.copyTo(output) }
                            if (copied != expectedSize) throw EOFException()
                        } ?: throw IllegalStateException(localized(R.string.error_open_target_file))
                    }

                    setMessage(localized(R.string.file_exported, entry.name))
                } catch (e: Exception) {
                    setMessage(describe(e))
                } finally {
                    setBusy(false)
                }
            }
            return
        }

        val current = session ?: return
        val base = _state.value.browser?.path ?: "/"
        val resolver = getApplication<Application>().contentResolver

        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_exporting_file))
            try {
                withContext(Dispatchers.IO) {
                    resolver.openOutputStream(uri, "wt").use { output ->
                        requireNotNull(output) { localized(R.string.error_write_selected_location) }
                        current.exportStream(joinPath(base, entry.name), output)
                    }
                }

                setMessage(localized(R.string.file_exported, entry.name))
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                setBusy(false)
            }
        }
    }

    /**
     * Copies [entry] into the cache directory in plaintext and hands it to
     * another app. The copy is granted read access for that intent only, so no
     * public directory is involved. Stale copies are removed on the next start.
     */
    fun openFile(entry: FsEntry) {
        if (_state.value.rootBrowsing) {
            // The mount point is outside the app's sandbox, so a content URI
            // cannot be granted for it. A file manager with root can reach it.
            setMessage(localized(
            R.string.root_file_open_file_manager,
            _state.value.activeRootMount?.mountPoint.orEmpty()
        ))
            return
        }

        val current = session ?: return
        val base = _state.value.browser?.path ?: "/"
        val context = getApplication<Application>()

        viewModelScope.launch {
            setBusy(true, localized(R.string.busy_preparing_file, entry.name))
            try {
                val target = withContext(Dispatchers.IO) {
                    val dir = File(context.cacheDir, EXPORT_DIR).apply { mkdirs() }
                    val file = File(dir, safeFileName(entry.name))
                    val temporary = File.createTempFile("export-", ".tmp", dir)
                    try {
                        temporary.outputStream().use { output ->
                            current.exportStream(joinPath(base, entry.name), output)
                        }
                        java.nio.file.Files.move(
                            temporary.toPath(), file.toPath(),
                            java.nio.file.StandardCopyOption.ATOMIC_MOVE,
                            java.nio.file.StandardCopyOption.REPLACE_EXISTING
                        )
                        file
                    } finally {
                        temporary.delete()
                    }
                }

                val uri = FileProvider.getUriForFile(
                    context,
                    "${context.packageName}.fileprovider",
                    target
                )

                val intent = Intent(Intent.ACTION_VIEW).apply {
                    setDataAndType(uri, mimeTypeOf(target.name))
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                }

                // createChooser builds a brand new intent, so the flags have to be
                // repeated on it: without NEW_TASK the chooser cannot be started
                // from an application context, and the URI grant has to reach the
                // chooser itself, not just the target it wraps.
                val chooser = Intent.createChooser(intent, localized(R.string.open_with_title, entry.name)).apply {
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                }

                context.startActivity(chooser)
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                setBusy(false)
            }
        }
    }

    // --- helpers ------------------------------------------------------------

    private fun runFsOperation(label: String, block: suspend () -> Unit) {
        viewModelScope.launch {
            setBusy(true, label)
            try {
                withContext(Dispatchers.IO) { block() }
                refreshDirectory()
            } catch (e: Exception) {
                setMessage(describe(e))
            } finally {
                setBusy(false)
            }
        }
    }

    private fun buildBrowserState(
        session: VeraCryptSession,
        path: String,
        fsInfo: FsInfo
    ): BrowserState {
        val info = session.info

        // compareBy calls its selector on every comparison, so lowercasing inside
        // the comparator would allocate one string per comparison - roughly
        // 133,000 of them for a directory with 10,000 entries. Pre-computing the
        // key does it once per entry instead.
        val entries = session.list(path)
            .map { it to it.name.lowercase(Locale.ROOT) }
            .sortedWith(
                compareByDescending<Pair<FsEntry, String>> { it.first.isDirectory }
                    .thenBy { it.second }
            )
            .map { it.first }

        return BrowserState(
            path = path,
            entries = entries,
            volumeInfo = info,
            fsInfo = fsInfo
        )
    }

    private fun queryDocumentSize(uri: Uri): Long? {
        val resolver = getApplication<Application>().contentResolver
        resolver.query(uri, arrayOf(android.provider.OpenableColumns.SIZE), null, null, null)
            ?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val index = cursor.getColumnIndex(android.provider.OpenableColumns.SIZE)
                    if (index >= 0 && !cursor.isNull(index)) {
                        return cursor.getLong(index).takeIf { it > 0L }
                    }
                }
            }
        return null
    }

    private fun queryDisplayName(uri: Uri): String? {
        val resolver = getApplication<Application>().contentResolver

        resolver.query(uri, arrayOf(android.provider.OpenableColumns.DISPLAY_NAME), null, null, null)
            ?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val index = cursor.getColumnIndex(android.provider.OpenableColumns.DISPLAY_NAME)
                    if (index >= 0) return cursor.getString(index)
                }
            }

        return uri.lastPathSegment
    }

    private fun joinPath(base: String, name: String): String =
        if (base == "/" || base.isEmpty()) "/$name" else "${base.trimEnd('/')}/$name"

    /** Keeps the export inside the cache directory whatever the FAT name is. */
    private fun safeFileName(name: String): String {
        val cleaned = name.replace('/', '_').replace('\\', '_').trim()

        return if (cleaned.isEmpty() || cleaned == "." || cleaned == "..") {
            "file.bin"
        } else {
            cleaned
        }
    }

    private fun mimeTypeOf(name: String): String {
        val extension = name.substringAfterLast('.', "").lowercase(Locale.US)

        return MimeTypeMap.getSingleton().getMimeTypeFromExtension(extension)
            ?: "application/octet-stream"
    }

    /** Plaintext copies of volume contents must not outlive the process. */
    private fun clearExportCache() {
        val dir = File(getApplication<Application>().cacheDir, EXPORT_DIR)

        if (dir.isDirectory) {
            dir.listFiles()?.forEach { runCatching { it.delete() } }
        }
    }

    private fun localized(resId: Int, vararg args: Any): String =
        AppLanguageManager.localizedContext(getApplication<Application>())
            .getString(resId, *args)

    private fun setBusy(busy: Boolean, label: String = "") {
        _state.update { it.copy(busy = busy, busyLabel = if (busy) label else "") }
    }

    private fun setMessage(message: String?) {
        _state.update { it.copy(message = message) }
    }

    fun consumeMessage() {
        _state.update { it.copy(message = null) }
    }

    private fun describe(e: Throwable): String = when (e) {
        is EOFException -> localized(R.string.error_incomplete_export)
        is VcException -> when (e.code) {
            VcException.NTFS_DRIVER_UNAVAILABLE -> localized(R.string.ntfs_driver_unavailable)
            VcException.WRONG_PASSWORD -> localized(R.string.error_wrong_password)
            VcException.NOT_FOUND -> localized(R.string.error_not_found)
            VcException.ALREADY_EXISTS -> localized(R.string.error_already_exists)
            VcException.NO_SPACE -> localized(R.string.error_no_space)
            VcException.ABORTED -> localized(R.string.error_operation_aborted)
            VcException.NOT_MOUNTED -> localized(R.string.error_not_mounted)
            else -> e.message ?: localized(R.string.error_native_code, e.code)
        }

        else -> e.message ?: e::class.java.simpleName
    }

    override fun onCleared() {
        super.onCleared()
        session?.let { current ->
            if (ActiveVolumeRegistry.retire(current)) current.close()
        }
        session = null

        // The view model is torn down when the activity finishes for good, which
        // is the last point at which a root mount can still be released.
        if (_state.value.rootMounts.isNotEmpty()) {
            try {
                VeraCryptNative.nativeCleanupStaleRootMounts()
            } catch (_: Throwable) {
                // Nothing useful can be done while tearing down.
            }
        }
    }

    companion object {
        private const val EXPORT_DIR = "exports"
        private const val PREFS_NAME = "vera_settings"
        private const val PREF_PARALLEL_KDF = "parallel_kdf"
        private const val PREF_SHA512_HARDWARE = "sha512_hardware"
        private const val PREF_READ_ONLY = "read_only"
        private const val PREF_ROOT_MOUNT = "root_mount"
        private val rekeyCleanup = java.util.concurrent.atomic.AtomicBoolean(false)
    }
}
