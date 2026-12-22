package io.github.make_the_snow_fall.snowvault.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.filled.MoreVert
import androidx.compose.material3.DropdownMenu
import androidx.compose.foundation.layout.heightIn
import android.hardware.usb.UsbDevice
import android.net.Uri
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.ArrowBack
import androidx.compose.material.icons.filled.CreateNewFolder
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.Description
import androidx.compose.material.icons.filled.DriveFileRenameOutline
import androidx.compose.material.icons.filled.FileDownload
import androidx.compose.material.icons.filled.FileUpload
import androidx.compose.material.icons.filled.Folder
import androidx.compose.material.icons.filled.Lock
import androidx.compose.material.icons.filled.OpenInNew
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Verified
import androidx.compose.material.icons.filled.Visibility
import androidx.compose.material.icons.filled.VisibilityOff
import androidx.compose.material.icons.outlined.FolderOpen
import androidx.compose.material.icons.outlined.Settings
import androidx.compose.material.icons.outlined.Storage
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExposedDropdownMenuBox
import androidx.compose.material3.ExposedDropdownMenuDefaults
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import io.github.make_the_snow_fall.snowvault.AppLanguageManager
import io.github.make_the_snow_fall.snowvault.R
import io.github.make_the_snow_fall.snowvault.usb.PartitionInfo
import io.github.make_the_snow_fall.snowvault.usb.PartitionTable
import io.github.make_the_snow_fall.snowvault.vc.CreateProgress
import io.github.make_the_snow_fall.snowvault.vc.FsEntry
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

private enum class HomeDestination(val titleRes: Int) {
    CONTAINERS(R.string.home_containers),
    DISKS(R.string.home_disks),
    SETTINGS(R.string.home_settings)
}

private data class AppLanguageOption(val languageTag: String, val labelRes: Int)

// Add each new translation here and to res/xml/locales_config.xml.
private val supportedAppLanguages = listOf(
    AppLanguageOption("", R.string.language_follow_system),
    AppLanguageOption("zh-CN", R.string.language_simplified_chinese),
    AppLanguageOption("en", R.string.language_english)
)

@Composable
fun VeraApp(viewModel: VeraViewModel = viewModel()) {
    val state by viewModel.state.collectAsState()
    val snackbarHostState = remember { SnackbarHostState() }
    var homeDestination by rememberSaveable { mutableStateOf(HomeDestination.CONTAINERS) }

    LaunchedEffect(state.message) {
        val message = state.message
        if (message != null) {
            snackbarHostState.showSnackbar(message)
            viewModel.consumeMessage()
        }
    }

    Scaffold(snackbarHost = { SnackbarHost(snackbarHostState) }) { padding ->
        Box(modifier = Modifier.fillMaxSize().padding(padding)) {
            if (state.browser == null) {
                HomeScreen(
                    state = state,
                    viewModel = viewModel,
                    selectedPage = homeDestination,
                    onPageSelected = { homeDestination = it }
                )
            } else {
                BrowserScreen(state, viewModel)
            }

            if (state.busy) {
                BusyOverlay(state.busyLabel)
            }
        }
    }
}
@Composable
private fun BusyOverlay(label: String) {
    Surface(
        modifier = Modifier.fillMaxSize(),
        color = MaterialTheme.colorScheme.scrim.copy(alpha = 0.45f)
    ) {
        Column(
            modifier = Modifier.fillMaxSize(),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.Center
        ) {
            CircularProgressIndicator()
            if (label.isNotEmpty()) {
                Spacer(modifier = Modifier.height(12.dp))
                Text(label, color = MaterialTheme.colorScheme.onSurface)
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Home
// ---------------------------------------------------------------------------

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun HomeScreen(
    state: UiState,
    viewModel: VeraViewModel,
    selectedPage: HomeDestination,
    onPageSelected: (HomeDestination) -> Unit
) {
    var notices by rememberSaveable { mutableStateOf(false) }
    if (notices) {
        NoticesPage { notices = false }
        return
    }

    var showCreate by remember { mutableStateOf(false) }
    var pendingFile by remember { mutableStateOf<File?>(null) }
    var pendingSafUri by remember { mutableStateOf<Uri?>(null) }
    var selectedPartition by remember { mutableStateOf<PartitionInfo?>(null) }
    var usbPasswordRequested by remember { mutableStateOf(false) }

    val importContainerLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.OpenDocument()
    ) { uri -> uri?.let(viewModel::importContainer) }

    val safContainerLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.OpenDocument()
    ) { uri -> pendingSafUri = uri }

    Column(modifier = Modifier.fillMaxSize()) {
        TopAppBar(
            title = { Text(stringResource(selectedPage.titleRes)) },
            windowInsets = WindowInsets(0, 0, 0, 0),
            actions = {
                if (selectedPage == HomeDestination.CONTAINERS) {
                    IconButton(onClick = viewModel::refresh) {
                        Icon(Icons.Default.Refresh, contentDescription = stringResource(R.string.refresh_containers))
                    }
                }
            }
        )

        Box(modifier = Modifier.weight(1f).fillMaxWidth()) {
            when (selectedPage) {
                HomeDestination.SETTINGS -> SettingsPage(state, viewModel) { notices = true }
                HomeDestination.CONTAINERS -> ContainersPage(
                    state = state,
                    onCreate = { showCreate = true },
                    onImport = { importContainerLauncher.launch(arrayOf("*/*")) },
                    onOpenSaf = { safContainerLauncher.launch(arrayOf("*/*")) },
                    onOpenContainer = { pendingFile = it },
                    viewModel = viewModel
                )
                HomeDestination.DISKS -> DiskMountPage(
                    state = state,
                    onScan = viewModel::scanUsbDevices,
                    onOpenDevice = viewModel::onUsbDeviceClicked
                )
            }
        }

        NavigationBar(
            containerColor = MaterialTheme.colorScheme.surface,
            tonalElevation = 0.dp
        ) {
            HomeDestination.entries.forEach { destination ->
                val icon = when (destination) {
                    HomeDestination.SETTINGS -> Icons.Outlined.Settings
                    HomeDestination.CONTAINERS -> Icons.Outlined.FolderOpen
                    HomeDestination.DISKS -> Icons.Outlined.Storage
                }
                NavigationBarItem(
                    selected = selectedPage == destination,
                    onClick = { onPageSelected(destination) },
                    icon = { Icon(icon, contentDescription = null) },
                    label = { ActionLabel(destination.titleRes) },
                    alwaysShowLabel = true
                )
            }
        }
    }

    if (showCreate) {
        CreateContainerDialog(
            state = state,
            onDismiss = { showCreate = false },
            onCreate = { name, sizeMb, password, pim, cipher, hash, quick ->
                showCreate = false
                viewModel.createContainer(name, sizeMb, password, pim, cipher, hash, quick)
            }
        )
    }

    pendingFile?.let { file ->
        PasswordDialog(
            title = stringResource(R.string.open_container_named, file.name),
            onDismiss = { pendingFile = null },
            onConfirm = { password, pim, backup ->
                pendingFile = null
                viewModel.openContainer(file, password, pim, backup)
            }
        )
    }

    pendingSafUri?.let { uri ->
        PasswordDialog(
            title = stringResource(R.string.open_saf_container),
            onDismiss = { pendingSafUri = null },
            onConfirm = { password, pim, backup ->
                pendingSafUri = null
                viewModel.openSafContainer(uri, password, pim, backup)
            }
        )
    }

    state.usbPending?.let { pending ->
        val deviceName = pending.device.productName ?: pending.device.deviceName

        if (pending.partitions.isNotEmpty() && !usbPasswordRequested) {
            PartitionPickerDialog(
                deviceName = deviceName,
                partitions = pending.partitions,
                verdicts = pending.verdicts,
                onDismiss = viewModel::cancelUsb,
                onSelect = { partition ->
                    selectedPartition = partition
                    usbPasswordRequested = true
                }
            )
        } else {
            PasswordDialog(
                title = stringResource(R.string.open_usb_device, deviceName),
                onDismiss = {
                    usbPasswordRequested = false
                    viewModel.cancelUsb()
                },
                onConfirm = { password, pim, backup ->
                    usbPasswordRequested = false
                    viewModel.openUsbPartition(
                        if (pending.partitions.isEmpty()) null else selectedPartition,
                        password,
                        pim,
                        backup
                    )
                }
            )
        }
    }

    state.creation?.let { creation ->
        CreationProgressDialog(creation, onAbort = viewModel::abortCreation)
    }
}

@Composable
private fun SettingsPage(state: UiState, viewModel: VeraViewModel, onNotices: () -> Unit) {
    LazyColumn(
        modifier = Modifier.fillMaxSize().padding(horizontal = 16.dp),
        contentPadding = PaddingValues(vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        item { SettingsLinks(onNotices) }
        item {
            Card(modifier = Modifier.fillMaxWidth()) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Text(
                        text = stringResource(R.string.kernel_version, state.version.ifEmpty { stringResource(R.string.unknown) }),
                        style = MaterialTheme.typography.titleMedium
                    )
                    Spacer(modifier = Modifier.height(8.dp))

                    state.acceleration?.let { acceleration ->
                        Text(
                            text = stringResource(
                                R.string.hardware_acceleration,
                                onOff(acceleration.aes),
                                onOff(acceleration.sha256),
                                onOff(acceleration.sha512)
                            ),
                            style = MaterialTheme.typography.bodyMedium
                        )
                        if (acceleration.sha512SelfTestFailed) {
                            Text(
                                text = stringResource(R.string.sha512_hardware_self_test_failed),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.error
                            )
                        }
                    }

                    Spacer(modifier = Modifier.height(8.dp))
                    Text(
                        text = state.selfTestResult ?: stringResource(R.string.self_test_not_run),
                        style = MaterialTheme.typography.bodyMedium
                    )
                    OutlinedButton(
                        onClick = viewModel::runSelfTest,
                        modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp),
                        enabled = !state.busy
                    ) {
                        Icon(Icons.Default.Verified, contentDescription = null)
                        Spacer(modifier = Modifier.width(8.dp))
                        ActionLabel(R.string.run_crypto_self_test)
                    }
                }
            }
        }

        item {
            Card(modifier = Modifier.fillMaxWidth()) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Text(stringResource(R.string.crypto_mount_settings), style = MaterialTheme.typography.titleMedium)
                    Spacer(modifier = Modifier.height(8.dp))
                    SettingSwitchRow(
                        title = stringResource(R.string.parallel_kdf_title),
                        summary = stringResource(R.string.parallel_kdf_summary),
                        checked = state.parallelKdf,
                        enabled = !state.busy,
                        onCheckedChange = viewModel::setParallelKdf
                    )
                    SettingSwitchRow(
                        title = stringResource(R.string.sha512_hardware_title),
                        summary = stringResource(R.string.sha512_hardware_summary),
                        checked = state.sha512Hardware,
                        enabled = !state.busy,
                        onCheckedChange = viewModel::setSha512Hardware
                    )
                    SettingSwitchRow(
                        title = stringResource(R.string.readonly_title),
                        summary = stringResource(R.string.readonly_summary),
                        checked = state.readOnly,
                        enabled = !state.busy,
                        onCheckedChange = viewModel::setReadOnly
                    )
                    SettingSwitchRow(
                        title = stringResource(R.string.root_mount_title),
                        summary = if (state.rootAvailable) {
                            stringResource(R.string.root_mount_available_summary)
                        } else {
                            stringResource(R.string.root_mount_unavailable_summary)
                        },
                        checked = state.rootMount && state.rootAvailable,
                        enabled = !state.busy && state.rootAvailable,
                        onCheckedChange = viewModel::setRootMount
                    )
                }
            }
        }

        item { LanguagePreferenceCard() }

        item {
            MountedVolumesCard(state = state, viewModel = viewModel)
        }
    }
}

@Composable
private fun LanguagePreferenceCard() {
    val context = LocalContext.current
    val options = supportedAppLanguages.map { option ->
        option.languageTag to stringResource(option.labelRes)
    }
    val currentTag = AppLanguageManager.currentLanguageTag(context)
    val selectedTag = when {
        currentTag.isBlank() -> ""
        else -> supportedAppLanguages.firstOrNull { option ->
            option.languageTag.isNotBlank() &&
                Locale.forLanguageTag(option.languageTag).language ==
                Locale.forLanguageTag(currentTag).language
        }?.languageTag ?: ""
    }
    val selectedLabel = options.first { it.first == selectedTag }.second

    Card(modifier = Modifier.fillMaxWidth()) {
        Column(modifier = Modifier.padding(16.dp)) {
            OptionDropdown(
                label = stringResource(R.string.language_title),
                options = options.map { it.second },
                selected = selectedLabel,
                onSelected = { label ->
                    val languageTag = options.first { it.second == label }.first
                    AppLanguageManager.setLanguage(context, languageTag)
                }
            )
        }
    }
}

@Composable
private fun SettingSwitchRow(
    title: String,
    summary: String,
    checked: Boolean,
    enabled: Boolean,
    onCheckedChange: (Boolean) -> Unit
) {
    Row(
        modifier = Modifier.fillMaxWidth().padding(vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        Column(modifier = Modifier.weight(1f).padding(end = 16.dp)) {
            Text(title, style = MaterialTheme.typography.bodyLarge)
            Text(summary, style = MaterialTheme.typography.bodySmall)
        }
        Switch(
            checked = checked,
            onCheckedChange = onCheckedChange,
            enabled = enabled
        )
    }
}

@Composable
private fun MountedVolumesCard(state: UiState, viewModel: VeraViewModel) {
    Card(modifier = Modifier.fillMaxWidth()) {
        Column(modifier = Modifier.padding(16.dp)) {
            Text(stringResource(R.string.mount_status), style = MaterialTheme.typography.titleMedium)
            Spacer(modifier = Modifier.height(4.dp))
            val status = when {
                state.rootMounts.isNotEmpty() -> stringResource(
                    R.string.mounted_system_volumes_count,
                    state.rootMounts.size
                )
                !state.rootAvailable -> stringResource(R.string.root_not_detected)
                else -> stringResource(R.string.no_mounted_system_volumes)
            }
            Text(status, style = MaterialTheme.typography.bodyMedium)

            state.rootMounts.forEach { info ->
                Spacer(modifier = Modifier.height(8.dp))
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f).padding(end = 12.dp)) {
                        val kind = stringResource(
                            if (info.usbInterface == null) R.string.mount_kind_container
                            else R.string.mount_kind_usb
                        )
                        Text(
                            text = kind + " · " + info.label.ifEmpty { stringResource(R.string.unnamed) },
                            style = MaterialTheme.typography.bodyMedium
                        )
                        Text(info.mountPoint, style = MaterialTheme.typography.bodySmall)
                    }
                    OutlinedButton(
                        onClick = { viewModel.unmountRoot(info) },
                        modifier = Modifier.width(116.dp).heightIn(min = 48.dp),
                        enabled = !state.busy
                    ) {
                        ActionLabel(R.string.unmount)
                    }
                }
            }
        }
    }
}

@Composable
private fun ContainersPage(
    state: UiState,
    onCreate: () -> Unit,
    onImport: () -> Unit,
    onOpenSaf: () -> Unit,
    onOpenContainer: (File) -> Unit,
    viewModel: VeraViewModel
) {
    LazyColumn(
        modifier = Modifier.fillMaxSize().padding(horizontal = 16.dp),
        contentPadding = PaddingValues(vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)
    ) {
        item {
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Button(onClick = onCreate, modifier = Modifier.weight(1f).heightIn(min = 48.dp), enabled = !state.busy) {
                    Icon(Icons.Default.Lock, contentDescription = null)
                    Spacer(modifier = Modifier.width(8.dp))
                    ActionLabel(R.string.new_container)
                }
                OutlinedButton(onClick = onImport, modifier = Modifier.weight(1f).heightIn(min = 48.dp), enabled = !state.busy) {
                    Icon(Icons.Default.FileUpload, contentDescription = null)
                    Spacer(modifier = Modifier.width(8.dp))
                    ActionLabel(R.string.import_container)
                }
            }
        }

        item {
            OutlinedButton(onClick = onOpenSaf, modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp), enabled = !state.busy) {
                Icon(Icons.Default.Description, contentDescription = null)
                Spacer(modifier = Modifier.width(8.dp))
                ActionLabel(R.string.open_container_from_saf)
            }
            Text(
                text = stringResource(R.string.saf_container_help),
                style = MaterialTheme.typography.bodySmall
            )
        }

        item {
            Text(
                text = stringResource(R.string.local_containers_count, state.containers.size),
                style = MaterialTheme.typography.titleMedium
            )
            Text(
                text = viewModel.containerDirectory.absolutePath,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.75f)
            )
        }

        if (state.containers.isEmpty()) {
            item {
                Text(
                    text = stringResource(R.string.no_containers),
                    style = MaterialTheme.typography.bodyMedium
                )
            }
        } else {
            items(state.containers, key = { it.absolutePath }) { file ->
                ContainerRow(
                    file = file,
                    onOpen = { onOpenContainer(file) },
                    viewModel = viewModel,
                    enabled = !state.busy,
                    readOnly = state.readOnly
                )
            }
        }
    }
}

@Composable
private fun DiskMountPage(
    state: UiState,
    onScan: () -> Unit,
    onOpenDevice: (UsbDevice) -> Unit
) {
    LazyColumn(
        modifier = Modifier.fillMaxSize().padding(horizontal = 16.dp),
        contentPadding = PaddingValues(vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)
    ) {
        item {
            Card(modifier = Modifier.fillMaxWidth()) {
                Row(
                    modifier = Modifier.fillMaxWidth().padding(16.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    Column(modifier = Modifier.weight(1f).padding(end = 12.dp)) {
                        Text(stringResource(R.string.usb_mount_title), style = MaterialTheme.typography.titleMedium)
                        Text(
                            text = if (state.rootMount && state.rootAvailable) {
                                stringResource(R.string.usb_root_mount_summary)
                            } else {
                                stringResource(R.string.usb_scan_summary)
                            },
                            style = MaterialTheme.typography.bodySmall
                        )
                    }
                    Button(onClick = onScan, enabled = !state.busy, modifier = Modifier.width(124.dp).heightIn(min = 48.dp)) {
                        Icon(Icons.Default.Refresh, contentDescription = null)
                        Spacer(modifier = Modifier.width(6.dp))
                        ActionLabel(R.string.scan)
                    }
                }
            }
        }

        if (state.usbDevices.isEmpty()) {
            item {
                Text(
                    text = stringResource(R.string.no_usb_devices),
                    style = MaterialTheme.typography.bodyMedium
                )
            }
        } else {
            items(state.usbDevices, key = { it.deviceName }) { device ->
                UsbDeviceRow(
                    device = device,
                    onOpen = { onOpenDevice(device) }
                )
            }
        }
    }
}
@Composable
private fun PartitionPickerDialog(
    deviceName: String,
    partitions: List<PartitionInfo>,
    verdicts: List<PartitionTable.PartitionVerdict>,
    onDismiss: () -> Unit,
    onSelect: (PartitionInfo?) -> Unit
) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.choose_partition)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(stringResource(R.string.partition_choose_description, deviceName, partitions.size))

                partitions.forEachIndexed { index, partition ->
                    Card(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clickable { onSelect(partition) }
                    ) {
                        Column(modifier = Modifier.padding(12.dp)) {
                            Text(
                                text = stringResource(R.string.partition_label, partition.index, stringResource(partitionTypeRes(partition.typeId))),
                                style = MaterialTheme.typography.titleSmall
                            )
                            Text(
                                text = stringResource(R.string.partition_details, partition.scheme, partition.typeId, partition.startLba),
                                style = MaterialTheme.typography.bodySmall
                            )
                            Text(
                                text = formatSize(partition.sizeBytes),
                                style = MaterialTheme.typography.bodySmall
                            )
                            verdicts.getOrNull(index)?.let { verdict ->
                                Text(
                                    text = stringResource(verdictLabelRes(verdict.content)),
                                    style = MaterialTheme.typography.bodySmall,
                                    color = verdictColor(verdict.content)
                                )
                            }
                            partition.name?.let {
                                Text(it, style = MaterialTheme.typography.bodySmall)
                            }
                        }
                    }
                }

                OutlinedButton(
                    onClick = { onSelect(null) },
                    modifier = Modifier.fillMaxWidth()
                ) {
                    ActionLabel(R.string.whole_device_encrypted)
                }
            }
        },
        confirmButton = {},
        dismissButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) } }
    )
}

@Composable
private fun UsbDeviceRow(device: UsbDevice, onOpen: () -> Unit) {
    Card(modifier = Modifier.fillMaxWidth().clickable(onClick = onOpen)) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(16.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Icon(Icons.Default.Lock, contentDescription = null)
            Spacer(modifier = Modifier.width(12.dp))
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = device.productName ?: device.deviceName,
                    style = MaterialTheme.typography.titleSmall
                )
                Text(
                    text = String.format(
                        Locale.US,
                        "%s · VID %04X PID %04X",
                        device.deviceName,
                        device.vendorId,
                        device.productId
                    ),
                    style = MaterialTheme.typography.bodySmall
                )
            }
        }
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun ContainerRow(file: File, viewModel: VeraViewModel, enabled: Boolean, readOnly: Boolean, onOpen: () -> Unit) {
    var expanded by remember { mutableStateOf(false) }
    var dialog by remember { mutableStateOf<Int?>(null) }
    val export = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("application/octet-stream")
    ) { uri -> if (uri != null) viewModel.exportContainer(file, uri) }

    Card(modifier = Modifier.fillMaxWidth().combinedClickable(
        enabled = enabled,
        onClick = onOpen,
        onLongClickLabel = stringResource(R.string.container_actions),
        onLongClick = { expanded = true }
    )) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(start = 16.dp, end = 4.dp, top = 8.dp, bottom = 8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Icon(Icons.Default.Lock, contentDescription = null)
            Spacer(modifier = Modifier.width(12.dp))
            Column(modifier = Modifier.weight(1f)) {
                Text(file.name, style = MaterialTheme.typography.titleSmall)
                Text(formatSize(file.length()), style = MaterialTheme.typography.bodySmall)
            }
            Box {
                IconButton(onClick = { expanded = true }, enabled = enabled) {
                    Icon(Icons.Default.MoreVert, stringResource(R.string.container_actions))
                }
                DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
                    listOf(R.string.rename, R.string.change_password, R.string.export_container, R.string.delete)
                        .forEach { action ->
                            DropdownMenuItem(
                                text = { Text(stringResource(action)) },
                                enabled = enabled && (!readOnly || action == R.string.export_container),
                                onClick = {
                                    expanded = false
                                    if (action == R.string.export_container) export.launch(file.name)
                                    else dialog = action
                                }
                            )
                        }
                }
            }
        }
    }
    val dismiss = { dialog = null }
    when (dialog) {
        R.string.rename -> NameDialog(stringResource(R.string.rename), file.name, dismiss) {
            dismiss()
            viewModel.renameContainer(file, it)
        }
        R.string.change_password -> PasswordChangeDialog(file.name, dismiss) { current, replacement, pim ->
            dismiss()
            viewModel.changeContainerPassword(file, current, replacement, pim)
        }
        R.string.delete -> AlertDialog(
            onDismissRequest = dismiss,
            title = { Text(stringResource(R.string.remove_container, file.name)) },
            confirmButton = {
                TextButton(onClick = {
                    dismiss()
                    viewModel.deleteContainer(file)
                }) {
                    ActionLabel(R.string.delete)
                }
            },
            dismissButton = { TextButton(onClick = dismiss) { ActionLabel(R.string.cancel) } }
        )
    }
}

@Composable
private fun PasswordChangeDialog(
    fileName: String,
    dismiss: () -> Unit,
    confirm: (String, String, Int) -> Unit
) {
    var current by remember { mutableStateOf("") }
    var replacement by remember { mutableStateOf("") }
    var repeated by remember { mutableStateOf("") }
    var pimText by remember { mutableStateOf("") }
    val pim = pimText.ifEmpty { "0" }.toIntOrNull()
    val error = when {
        pim == null || pim !in 0..2147468 -> R.string.invalid_pim
        replacement.isNotEmpty() && current == replacement -> R.string.same_password
        replacement.toByteArray().size > 128 -> R.string.password_limits
        repeated.isNotEmpty() && repeated != replacement -> R.string.error_password_mismatch
        else -> null
    }
    AlertDialog(
        onDismissRequest = dismiss,
        title = { Text(stringResource(R.string.change_password)) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(fileName)
                Text(stringResource(R.string.password_hint), style = MaterialTheme.typography.bodySmall)
                Text(stringResource(R.string.password_limits), style = MaterialTheme.typography.bodySmall)
                ChangePasswordField(current, R.string.password) { current = it }
                OutlinedTextField(
                    value = pimText,
                    onValueChange = { pimText = it },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.NumberPassword),
                    singleLine = true,
                    label = { Text(stringResource(R.string.pim_optional)) }
                )
                ChangePasswordField(replacement, R.string.new_password) { replacement = it }
                ChangePasswordField(repeated, R.string.confirm_password) { repeated = it }
                if (error != null) Text(stringResource(error), color = MaterialTheme.colorScheme.error)
            }
        },
        confirmButton = {
            TextButton(
                enabled = error == null && current.isNotEmpty() && replacement.isNotEmpty() && repeated == replacement,
                onClick = { confirm(current, replacement, requireNotNull(pim)) }
            ) { ActionLabel(R.string.confirm) }
        },
        dismissButton = { TextButton(onClick = dismiss) { ActionLabel(R.string.cancel) } }
    )
}

@Composable
private fun ChangePasswordField(value: String, label: Int, onChange: (String) -> Unit) {
    var visible by remember { mutableStateOf(false) }
    PasswordField(value, onChange, stringResource(label), visible) { visible = !visible }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun CreateContainerDialog(
    state: UiState,
    onDismiss: () -> Unit,
    onCreate: (String, Long, CharArray, Int, String, String, Boolean) -> Unit
) {
    var name by remember { mutableStateOf("secret.hc") }
    var sizeText by remember { mutableStateOf("64") }
    var password by remember { mutableStateOf("") }
    var confirm by remember { mutableStateOf("") }
    var revealed by remember { mutableStateOf(false) }
    var pimText by remember { mutableStateOf("") }
    var quick by remember { mutableStateOf(false) }
    var cipher by remember { mutableStateOf(state.ciphers.firstOrNull()?.name ?: "AES") }
    var hash by remember { mutableStateOf(state.hashes.firstOrNull()?.name ?: "HMAC-SHA-512") }
    var error by remember { mutableStateOf<String?>(null) }
    val errorEnterFileName = stringResource(R.string.error_enter_file_name)
    val errorMinimumSize = stringResource(R.string.error_min_container_size, 2)
    val errorEnterPassword = stringResource(R.string.error_enter_password)
    val errorPasswordsDoNotMatch = stringResource(R.string.error_password_mismatch)

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.new_container)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedTextField(
                    value = name,
                    onValueChange = { name = it },
                    label = { Text(stringResource(R.string.file_name)) },
                    singleLine = true
                )

                OutlinedTextField(
                    value = sizeText,
                    onValueChange = { sizeText = it.filter { c -> c.isDigit() } },
                    label = { Text(stringResource(R.string.size_mb)) },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    singleLine = true
                )

                PasswordField(
                    value = password,
                    onValueChange = { password = it },
                    label = stringResource(R.string.password),
                    revealed = revealed,
                    onToggleReveal = { revealed = !revealed }
                )

                PasswordField(
                    value = confirm,
                    onValueChange = { confirm = it },
                    label = stringResource(R.string.confirm_password),
                    revealed = revealed,
                    onToggleReveal = { revealed = !revealed }
                )

                OptionDropdown(
                    label = stringResource(R.string.cipher),
                    options = state.ciphers.map { it.name },
                    selected = cipher,
                    onSelected = { cipher = it }
                )

                OptionDropdown(
                    label = stringResource(R.string.hash),
                    options = state.hashes.map { it.name },
                    selected = hash,
                    onSelected = { hash = it }
                )

                OutlinedTextField(
                    value = pimText,
                    onValueChange = { pimText = it.filter { c -> c.isDigit() } },
                    label = { Text(stringResource(R.string.pim_optional_default)) },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    singleLine = true
                )

                Row(verticalAlignment = Alignment.CenterVertically) {
                    Checkbox(checked = quick, onCheckedChange = { quick = it })
                    Text(stringResource(R.string.quick_format))
                }

                error?.let {
                    Text(it, color = MaterialTheme.colorScheme.error)
                }
            }
        },
        confirmButton = {
            TextButton(onClick = {
                val size = sizeText.toLongOrNull()
                when {
                    name.isBlank() -> error = errorEnterFileName
                    size == null || size < 2 -> error = errorMinimumSize
                    password.isEmpty() -> error = errorEnterPassword
                    password != confirm -> error = errorPasswordsDoNotMatch
                    else -> {
                        error = null
                        onCreate(
                            name.trim(),
                            size,
                            password.toCharArray(),
                            pimText.toIntOrNull() ?: 0,
                            cipher,
                            hash,
                            quick
                        )
                    }
                }
            }) { Text(stringResource(R.string.create)) }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) } }
    )
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun OptionDropdown(
    label: String,
    options: List<String>,
    selected: String,
    onSelected: (String) -> Unit
) {
    var expanded by remember { mutableStateOf(false) }

    ExposedDropdownMenuBox(
        expanded = expanded,
        onExpandedChange = { expanded = !expanded }
    ) {
        OutlinedTextField(
            value = selected,
            onValueChange = {},
            readOnly = true,
            label = { Text(label) },
            trailingIcon = { ExposedDropdownMenuDefaults.TrailingIcon(expanded = expanded) },
            modifier = Modifier.menuAnchor().fillMaxWidth()
        )

        ExposedDropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
            options.forEach { option ->
                DropdownMenuItem(
                    text = { Text(option) },
                    onClick = {
                        onSelected(option)
                        expanded = false
                    }
                )
            }
        }
    }
}

/**
 * Password input with a reveal toggle. The characters are hidden by default;
 * the user has to tap the eye to see them, which keeps the password off the
 * screen when someone is looking over the shoulder.
 */
@Composable
private fun PasswordField(
    value: String,
    onValueChange: (String) -> Unit,
    label: String,
    revealed: Boolean,
    onToggleReveal: () -> Unit
) {
    OutlinedTextField(
        value = value,
        onValueChange = onValueChange,
        label = { Text(label) },
        singleLine = true,
        visualTransformation = if (revealed) {
            VisualTransformation.None
        } else {
            PasswordVisualTransformation()
        },
        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password),
        trailingIcon = {
            IconButton(onClick = onToggleReveal) {
                Icon(
                    imageVector = if (revealed) {
                        Icons.Default.VisibilityOff
                    } else {
                        Icons.Default.Visibility
                    },
                    contentDescription = if (revealed) stringResource(R.string.hide_password) else stringResource(R.string.show_password)
                )
            }
        }
    )
}

@Composable
private fun PasswordDialog(
    title: String,
    onDismiss: () -> Unit,
    onConfirm: (CharArray, Int, Boolean) -> Unit
) {
    var password by remember { mutableStateOf("") }
    var pimText by remember { mutableStateOf("") }
    var backup by remember { mutableStateOf(false) }
    var revealed by remember { mutableStateOf(false) }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                PasswordField(
                    value = password,
                    onValueChange = { password = it },
                    label = stringResource(R.string.password),
                    revealed = revealed,
                    onToggleReveal = { revealed = !revealed }
                )

                OutlinedTextField(
                    value = pimText,
                    onValueChange = { pimText = it.filter { c -> c.isDigit() } },
                    label = { Text(stringResource(R.string.pim_optional)) },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    singleLine = true
                )

                Row(verticalAlignment = Alignment.CenterVertically) {
                    Checkbox(checked = backup, onCheckedChange = { backup = it })
                    Text(stringResource(R.string.use_backup_header))
                }
            }
        },
        confirmButton = {
            TextButton(onClick = {
                onConfirm(password.toCharArray(), pimText.toIntOrNull() ?: 0, backup)
            }) { Text(stringResource(R.string.open)) }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) } }
    )
}

@Composable
private fun CreationProgressDialog(creation: CreationState, onAbort: () -> Unit) {
    val progress = creation.progress

    AlertDialog(
        onDismissRequest = {},
        title = { Text(stringResource(R.string.creating_named, creation.name)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                LinearProgressIndicator(
                    progress = progress.percent / 100f,
                    modifier = Modifier.fillMaxWidth()
                )
                Text("${progress.percent}%  ${stageLabel(progress.stage)}")
                Text(
                    "${formatSize(progress.sizeDone)} / ${formatSize(progress.totalSize)}",
                    style = MaterialTheme.typography.bodySmall
                )
            }
        },
        confirmButton = {
            TextButton(onClick = onAbort) { Text(stringResource(R.string.abort)) }
        }
    )
}

@Composable
private fun stageLabel(stage: Int): String = when (stage) {
    CreateProgress.STAGE_NOT_STARTED -> stringResource(R.string.stage_preparing)
    CreateProgress.STAGE_WRITING_DATA -> stringResource(R.string.stage_writing_data)
    CreateProgress.STAGE_WRITING_BACKUP_HEADER -> stringResource(R.string.stage_writing_backup_header)
    CreateProgress.STAGE_FLUSHING_DATA -> stringResource(R.string.stage_flushing)
    CreateProgress.STAGE_FINISHED -> stringResource(R.string.stage_finished)
    CreateProgress.STAGE_ABORTED -> stringResource(R.string.stage_aborted)
    CreateProgress.STAGE_ERROR -> stringResource(R.string.stage_error)
    else -> stringResource(R.string.stage_unknown)
}

// ---------------------------------------------------------------------------
// Browser
// ---------------------------------------------------------------------------

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun BrowserScreen(state: UiState, viewModel: VeraViewModel) {
    val browser = state.browser ?: return
    val canModify = !state.rootBrowsing && !state.readOnly && !browser.fsInfo.readOnly

    var showMkdir by remember { mutableStateOf(false) }
    var renameTarget by remember { mutableStateOf<FsEntry?>(null) }
    var exportTarget by remember { mutableStateOf<FsEntry?>(null) }

    val importFileLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.OpenDocument()
    ) { uri -> uri?.let(viewModel::importFile) }

    val systemFileManagerLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.OpenDocumentTree()
    ) { }

    val exportLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("*/*")
    ) { uri ->
        val entry = exportTarget
        exportTarget = null
        if (uri != null && entry != null) {
            viewModel.exportFile(entry, uri)
        }
    }

    Column(modifier = Modifier.fillMaxSize()) {
        TopAppBar(
            title = { Text(browser.path) },
            windowInsets = WindowInsets(0, 0, 0, 0),
            navigationIcon = {
                IconButton(onClick = viewModel::navigateUp) {
                    Icon(Icons.Default.ArrowBack, contentDescription = stringResource(R.string.navigate_up))
                }
            },
            actions = {
                IconButton(onClick = viewModel::refreshDirectory) {
                    Icon(Icons.Default.Refresh, contentDescription = stringResource(R.string.refresh))
                }
                IconButton(onClick = viewModel::closeSession) {
                    Icon(Icons.Default.Lock, contentDescription = stringResource(R.string.close_container))
                }
            }
        )

        Column(modifier = Modifier.fillMaxSize().padding(horizontal = 16.dp)) {
            Card(modifier = Modifier.fillMaxWidth()) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Text(
                        text = "${browser.volumeInfo.cipher} / ${browser.volumeInfo.kdf}",
                        style = MaterialTheme.typography.titleSmall
                    )
                    Spacer(modifier = Modifier.height(4.dp))
                    Text(
                        text = stringResource(R.string.filesystem_capacity, browser.fsInfo.type, formatSize(browser.fsInfo.totalBytes)),
                        style = MaterialTheme.typography.bodySmall
                    )
                    if (browser.fsInfo.readOnly && !state.rootBrowsing) {
                        Text(
                            text = stringResource(R.string.filesystem_readonly_notice),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.error
                        )
                    }
                    Text(
                        text = stringResource(R.string.volume_size_sector, formatSize(browser.volumeInfo.size), browser.volumeInfo.sectorSize),
                        style = MaterialTheme.typography.bodySmall
                    )
                    if (!state.rootBrowsing) {
                        Text(
                            text = stringResource(R.string.saf_provider_status),
                            style = MaterialTheme.typography.bodySmall
                        )
                    }
                }
            }

            Spacer(modifier = Modifier.height(12.dp))

            if (!state.rootBrowsing) {
                OutlinedButton(
                    onClick = {
                        viewModel.activeDocumentsTreeUri()?.let(systemFileManagerLauncher::launch)
                    },
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Icon(Icons.Default.Folder, contentDescription = null)
                    Spacer(modifier = Modifier.width(8.dp))
                    ActionLabel(R.string.browse_volume_in_system_picker)
                }
            }

            Spacer(modifier = Modifier.height(12.dp))

            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Button(
                    onClick = { showMkdir = true },
                    modifier = Modifier.weight(1f),
                    enabled = canModify
                ) {
                    Icon(Icons.Default.CreateNewFolder, contentDescription = null)
                    Spacer(modifier = Modifier.width(8.dp))
                    ActionLabel(R.string.new_folder)
                }

                OutlinedButton(
                    onClick = { importFileLauncher.launch(arrayOf("*/*")) },
                    modifier = Modifier.weight(1f),
                    enabled = canModify
                ) {
                    Icon(Icons.Default.FileUpload, contentDescription = null)
                    Spacer(modifier = Modifier.width(8.dp))
                    ActionLabel(R.string.import_file)
                }
            }

            Spacer(modifier = Modifier.height(12.dp))

            if (browser.entries.isEmpty()) {
                Text(stringResource(R.string.empty_directory), style = MaterialTheme.typography.bodyMedium)
            } else {
                LazyColumn(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    items(browser.entries, key = { it.name }) { entry ->
                        EntryRow(
                            entry = entry,
                            onOpen = {
                                if (entry.isDirectory) {
                                    val base = browser.path.trimEnd('/')
                                    viewModel.navigate("$base/${entry.name}")
                                }
                            },
                            onOpenFile = { viewModel.openFile(entry) },
                            onExport = {
                                exportTarget = entry
                                exportLauncher.launch(entry.name)
                            },
                            onRename = { renameTarget = entry },
                            onDelete = { viewModel.deleteEntry(entry) },
                            allowModify = canModify && !entry.isReadOnly
                        )
                    }
                }
            }
        }
    }

    if (showMkdir) {
        NameDialog(
            title = stringResource(R.string.new_folder),
            initial = "",
            onDismiss = { showMkdir = false },
            onConfirm = { name ->
                showMkdir = false
                viewModel.createDirectory(name)
            }
        )
    }

    renameTarget?.let { entry ->
        NameDialog(
            title = stringResource(R.string.rename),
            initial = entry.name,
            onDismiss = { renameTarget = null },
            onConfirm = { name ->
                renameTarget = null
                viewModel.renameEntry(entry, name)
            }
        )
    }
}

@Composable
private fun EntryRow(
    entry: FsEntry,
    onOpen: () -> Unit,
    onOpenFile: () -> Unit,
    onExport: () -> Unit,
    onRename: () -> Unit,
    onDelete: () -> Unit,
    allowModify: Boolean
) {
    Card(
        modifier = Modifier
            .fillMaxWidth()
            .then(if (entry.isDirectory) Modifier.clickable(onClick = onOpen) else Modifier)
    ) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Icon(
                imageVector = if (entry.isDirectory) Icons.Default.Folder else Icons.Default.Description,
                contentDescription = null,
                modifier = Modifier.size(24.dp)
            )

            Spacer(modifier = Modifier.width(12.dp))

            Column(modifier = Modifier.weight(1f)) {
                Text(entry.name, style = MaterialTheme.typography.titleSmall)
                Text(
                    text = if (entry.isDirectory) {
                        formatTime(entry.modified)
                    } else {
                        "${formatSize(entry.size)} · ${formatTime(entry.modified)}"
                    },
                    style = MaterialTheme.typography.bodySmall
                )
            }

            if (!entry.isDirectory) {
                IconButton(onClick = onOpenFile) {
                    Icon(Icons.Default.OpenInNew, contentDescription = stringResource(R.string.open))
                }

                IconButton(onClick = onExport) {
                    Icon(Icons.Default.FileDownload, contentDescription = stringResource(R.string.export))
                }
            }

            if (allowModify) {
                IconButton(onClick = onRename) {
                    Icon(Icons.Default.DriveFileRenameOutline, contentDescription = stringResource(R.string.rename))
                }

                IconButton(onClick = onDelete) {
                    Icon(Icons.Default.Delete, contentDescription = stringResource(R.string.delete))
                }
            }
        }
    }
}

@Composable
private fun NameDialog(
    title: String,
    initial: String,
    onDismiss: () -> Unit,
    onConfirm: (String) -> Unit
) {
    var value by remember { mutableStateOf(initial) }

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = {
            OutlinedTextField(
                value = value,
                onValueChange = { value = it },
                label = { Text(stringResource(R.string.name)) },
                singleLine = true
            )
        },
        confirmButton = {
            TextButton(
                onClick = { if (value.isNotBlank()) onConfirm(value.trim()) },
                enabled = value.isNotBlank()
            ) { Text(stringResource(R.string.confirm)) }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) } }
    )
}

// ---------------------------------------------------------------------------
// Formatting helpers
// ---------------------------------------------------------------------------

@Composable
private fun onOff(enabled: Boolean): String = stringResource(if (enabled) R.string.enabled_label else R.string.disabled_label)

/**
 * Only "could be encrypted" is worth highlighting: a plaintext filesystem is
 * a plain fact, and anything unreadable is a problem.
 */
private fun partitionTypeRes(typeId: String): Int = when (typeId.uppercase(Locale.ROOT)) {
    "C12A7328-F81F-11D2-BA4B-00A0C93EC93B" -> R.string.partition_type_efi
    "21686148-6449-6E6F-744E-656564454649" -> R.string.partition_type_bios
    "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7" -> R.string.partition_type_microsoft
    "0FC63DAF-8483-4772-8E79-3D69D8477DE4" -> R.string.partition_type_linux
    "933AC7E1-2EB4-4F13-B844-0E14E2AEF915" -> R.string.partition_type_linux_home
    "0X07" -> R.string.partition_type_ntfs_exfat
    "0X0B", "0X0C" -> R.string.partition_type_fat32
    "0X0E" -> R.string.partition_type_fat16
    "0X83" -> R.string.partition_type_linux
    "0X8E" -> R.string.partition_type_lvm
    "0XA5" -> R.string.partition_type_freebsd
    "0XAF" -> R.string.partition_type_hfs
    "0X05", "0X0F", "0X85" -> R.string.partition_type_extended_unsupported
    else -> R.string.partition_type_unknown
}

private fun verdictLabelRes(content: PartitionTable.PartitionContent): Int = when (content) {
    PartitionTable.PartitionContent.PlainFat -> R.string.verdict_plain_fat
    PartitionTable.PartitionContent.PlainExFat -> R.string.verdict_plain_exfat
    PartitionTable.PartitionContent.PlainNtfs -> R.string.verdict_plain_ntfs
    PartitionTable.PartitionContent.LikelyEncrypted -> R.string.verdict_likely_encrypted
    PartitionTable.PartitionContent.NotEncrypted -> R.string.verdict_no_filesystem
    PartitionTable.PartitionContent.Unknown -> R.string.verdict_unknown_content
}

@Composable
private fun verdictColor(content: PartitionTable.PartitionContent) = when (content) {
    PartitionTable.PartitionContent.LikelyEncrypted -> MaterialTheme.colorScheme.primary
    PartitionTable.PartitionContent.PlainFat,
    PartitionTable.PartitionContent.PlainExFat,
    PartitionTable.PartitionContent.PlainNtfs -> MaterialTheme.colorScheme.onSurfaceVariant
    else -> MaterialTheme.colorScheme.error
}

private fun formatSize(bytes: Long): String {
    if (bytes < 1024) return "$bytes B"

    val units = arrayOf("KB", "MB", "GB", "TB")
    var value = bytes.toDouble() / 1024
    var index = 0

    while (value >= 1024 && index < units.size - 1) {
        value /= 1024
        index++
    }

    return String.format(Locale.US, "%.1f %s", value, units[index])
}

private fun formatTime(epochSeconds: Long): String {
    if (epochSeconds <= 0) return "—"

    val formatter = SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.getDefault())
    return formatter.format(Date(epochSeconds * 1000))
}
