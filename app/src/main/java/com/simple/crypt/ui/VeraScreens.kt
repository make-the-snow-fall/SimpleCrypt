package com.simple.crypt.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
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
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.text.input.VisualTransformation
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import com.simple.crypt.usb.PartitionInfo
import com.simple.crypt.usb.PartitionTable
import com.simple.crypt.vc.CreateProgress
import com.simple.crypt.vc.FsEntry
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

@Composable
fun VeraApp(viewModel: VeraViewModel = viewModel()) {
    val state by viewModel.state.collectAsState()
    val snackbarHostState = remember { SnackbarHostState() }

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
                HomeScreen(state, viewModel)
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
private fun HomeScreen(state: UiState, viewModel: VeraViewModel) {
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
            title = { Text("SimpleCrypt") },
            // The Scaffold above already offsets the content by the system bars,
            // so applying the default insets here would add the status bar
            // height a second time.
            windowInsets = WindowInsets(0, 0, 0, 0),
            actions = {
                IconButton(onClick = viewModel::refresh) {
                    Icon(Icons.Default.Refresh, contentDescription = "刷新")
                }
            }
        )

        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(horizontal = 16.dp)
        ) {
            Card(modifier = Modifier.fillMaxWidth()) {
                Column(modifier = Modifier.padding(16.dp)) {
                    Text(
                        text = "内核版本 ${state.version.ifEmpty { "未知" }}",
                        style = MaterialTheme.typography.titleMedium
                    )
                    Spacer(modifier = Modifier.height(4.dp))

                    state.acceleration?.let { acceleration ->
                        Text(
                            text = "硬件加速：AES ${onOff(acceleration.aes)} · " +
                                "SHA-256 ${onOff(acceleration.sha256)} · " +
                                "SHA-512 ${onOff(acceleration.sha512)}",
                            style = MaterialTheme.typography.bodyMedium
                        )

                        if (acceleration.sha512SelfTestFailed) {
                            Text(
                                text = "SHA-512 硬件自检失败，已降级为纯软件实现",
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.error
                            )
                        }

                        Spacer(modifier = Modifier.height(4.dp))
                    }

                    Text(
                        text = state.selfTestResult ?: "尚未运行自检",
                        style = MaterialTheme.typography.bodyMedium
                    )
                    Spacer(modifier = Modifier.height(8.dp))

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = "并行尝试解密方法",
                                style = MaterialTheme.typography.bodyMedium
                            )
                            Text(
                                text = "默认按顺序尝试。卷使用 SHA-512 时无差别，" +
                                    "使用 Argon2 或 Streebog 时可明显加快。",
                                style = MaterialTheme.typography.bodySmall
                            )
                        }

                        // Switching while a key derivation is running would make
                        // the thread pool wait for it, so the toggle is locked
                        // while the app is busy.
                        Switch(
                            checked = state.parallelKdf,
                            onCheckedChange = viewModel::setParallelKdf,
                            enabled = !state.busy
                        )
                    }

                    Spacer(modifier = Modifier.height(8.dp))

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = "SHA-512 硬件加速",
                                style = MaterialTheme.typography.bodyMedium
                            )
                            Text(
                                text = "使用 ARMv8.2 指令加速密钥派生。自检失败时会自动关闭；" +
                                    "如遇兼容性问题可手动关闭，代价是打开卷变慢。",
                                style = MaterialTheme.typography.bodySmall
                            )
                        }

                        Switch(
                            checked = state.sha512Hardware,
                            onCheckedChange = viewModel::setSha512Hardware,
                            enabled = !state.busy
                        )
                    }

                    Spacer(modifier = Modifier.height(8.dp))

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = "只读模式",
                                style = MaterialTheme.typography.bodyMedium
                            )
                            Text(
                                text = "禁止写入卷内容，浏览和导出不受影响。" +
                                    "在不确定写入是否安全时打开。",
                                style = MaterialTheme.typography.bodySmall
                            )
                        }

                        Switch(
                            checked = state.readOnly,
                            onCheckedChange = viewModel::setReadOnly,
                            enabled = !state.busy
                        )
                    }

                    Spacer(modifier = Modifier.height(8.dp))

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Column(modifier = Modifier.weight(1f)) {
                            Text(
                                text = "使用 root 挂载",
                                style = MaterialTheme.typography.bodyMedium
                            )
                            Text(
                                text = if (state.rootAvailable) {
                                    "通过 dm-crypt 交给内核挂载，支持 NTFS、ext4 等所有文件系统。"
                                } else {
                                    "未检测到 root 权限，此选项不可用。"
                                },
                                style = MaterialTheme.typography.bodySmall
                            )
                        }

                        Switch(
                            checked = state.rootMount && state.rootAvailable,
                            onCheckedChange = viewModel::setRootMount,
                            enabled = !state.busy && state.rootAvailable
                        )
                    }

                    // Several volumes can be mounted at once, so each one gets its
                    // own row and its own unmount button. Pulling one out must not
                    // disturb a copy that is still running on another.
                    state.rootMounts.forEach { info ->
                        Spacer(modifier = Modifier.height(8.dp))

                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            Column(modifier = Modifier.weight(1f)) {
                                Text(
                                    text = if (info.label.isNotEmpty()) "已挂载：${info.label}" else "已挂载",
                                    style = MaterialTheme.typography.bodyMedium
                                )
                                Text(
                                    text = info.mountPoint,
                                    style = MaterialTheme.typography.bodySmall
                                )
                            }

                            OutlinedButton(
                                onClick = { viewModel.unmountRoot(info) },
                                enabled = !state.busy
                            ) {
                                Text("卸载")
                            }
                        }
                    }

                    Spacer(modifier = Modifier.height(8.dp))
                    OutlinedButton(onClick = viewModel::runSelfTest) {
                        Icon(Icons.Default.Verified, contentDescription = null)
                        Spacer(modifier = Modifier.width(8.dp))
                        Text("运行加密自检")
                    }
                }
            }

            Spacer(modifier = Modifier.height(10.dp))

            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Button(
                    onClick = { showCreate = true },
                    modifier = Modifier.weight(1f)
                ) {
                    Icon(Icons.Default.Lock, contentDescription = null)
                    Spacer(modifier = Modifier.width(8.dp))
                    Text("新建容器")
                }

                OutlinedButton(
                    onClick = { importContainerLauncher.launch(arrayOf("*/*")) },
                    modifier = Modifier.weight(1f)
                ) {
                    Icon(Icons.Default.FileUpload, contentDescription = null)
                    Spacer(modifier = Modifier.width(8.dp))
                    Text("导入容器")
                }
            }

            Spacer(modifier = Modifier.height(8.dp))
            OutlinedButton(
                onClick = { safContainerLauncher.launch(arrayOf("*/*")) },
                modifier = Modifier.fillMaxWidth()
            ) {
                Icon(Icons.Default.Description, contentDescription = null)
                Spacer(modifier = Modifier.width(8.dp))
                Text("从其他位置直接打开容器 (SAF)")
            }
            Text(
                text = "使用系统文件选择器授权，直接在应用内浏览；不会复制到本机容器目录。需要文件提供方支持随机访问，写入还要求文档可写。只读模式会以只读方式打开；SAF 不使用 Root 挂载。",
                style = MaterialTheme.typography.bodySmall
            )

            Spacer(modifier = Modifier.height(10.dp))

            Text("本机容器", style = MaterialTheme.typography.titleMedium)
            Spacer(modifier = Modifier.height(6.dp))

            if (state.containers.isEmpty()) {
                Text(
                    text = "还没有容器。点击「新建容器」创建一个，或导入已有的 VeraCrypt 文件。",
                    style = MaterialTheme.typography.bodyMedium
                )
            } else {
                LazyColumn(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    items(state.containers, key = { it.absolutePath }) { file ->
                        ContainerRow(
                            file = file,
                            onOpen = { pendingFile = file },
                            onDelete = { viewModel.deleteContainer(file) }
                        )
                    }
                }
            }

            Spacer(modifier = Modifier.height(16.dp))

            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                Text("USB 存储设备", style = MaterialTheme.typography.titleMedium)
                TextButton(onClick = viewModel::scanUsbDevices) { Text("扫描") }
            }

            if (state.usbDevices.isEmpty()) {
                Text(
                    text = "插入整盘加密的 U 盘后点击「扫描」。",
                    style = MaterialTheme.typography.bodyMedium
                )
            } else {
                LazyColumn(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    items(state.usbDevices, key = { it.deviceName }) { device ->
                        UsbDeviceRow(device = device, onOpen = { viewModel.onUsbDeviceClicked(device) })
                    }
                }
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
            title = "打开 ${file.name}",
            onDismiss = { pendingFile = null },
            onConfirm = { password, pim, backup ->
                pendingFile = null
                viewModel.openContainer(file, password, pim, backup)
            }
        )
    }

    pendingSafUri?.let { uri ->
        PasswordDialog(
            title = "打开 SAF 容器",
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
                title = "打开 USB 设备 $deviceName",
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
private fun PartitionPickerDialog(
    deviceName: String,
    partitions: List<PartitionInfo>,
    verdicts: List<PartitionTable.PartitionVerdict>,
    onDismiss: () -> Unit,
    onSelect: (PartitionInfo?) -> Unit
) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("选择分区") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("$deviceName 上有 ${partitions.size} 个分区，选择要打开的那个：")

                partitions.forEachIndexed { index, partition ->
                    Card(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clickable { onSelect(partition) }
                    ) {
                        Column(modifier = Modifier.padding(12.dp)) {
                            Text(
                                text = "分区 ${partition.index} · ${partition.typeName}",
                                style = MaterialTheme.typography.titleSmall
                            )
                            Text(
                                text = "${partition.scheme} ${partition.typeId} · 起始 LBA ${partition.startLba}",
                                style = MaterialTheme.typography.bodySmall
                            )
                            Text(
                                text = formatSize(partition.sizeBytes),
                                style = MaterialTheme.typography.bodySmall
                            )
                            verdicts.getOrNull(index)?.let { verdict ->
                                Text(
                                    text = verdict.label,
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
                    Text("整个设备（整盘加密）")
                }
            }
        },
        confirmButton = {},
        dismissButton = { TextButton(onClick = onDismiss) { Text("取消") } }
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

@Composable
private fun ContainerRow(file: File, onOpen: () -> Unit, onDelete: () -> Unit) {
    Card(modifier = Modifier.fillMaxWidth().clickable(onClick = onOpen)) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(16.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Icon(Icons.Default.Lock, contentDescription = null)
            Spacer(modifier = Modifier.width(12.dp))
            Column(modifier = Modifier.weight(1f)) {
                Text(file.name, style = MaterialTheme.typography.titleSmall)
                Text(formatSize(file.length()), style = MaterialTheme.typography.bodySmall)
            }
            IconButton(onClick = onDelete) {
                Icon(Icons.Default.Delete, contentDescription = "删除")
            }
        }
    }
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

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("新建容器") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedTextField(
                    value = name,
                    onValueChange = { name = it },
                    label = { Text("文件名") },
                    singleLine = true
                )

                OutlinedTextField(
                    value = sizeText,
                    onValueChange = { sizeText = it.filter { c -> c.isDigit() } },
                    label = { Text("大小（MB）") },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    singleLine = true
                )

                PasswordField(
                    value = password,
                    onValueChange = { password = it },
                    label = "密码",
                    revealed = revealed,
                    onToggleReveal = { revealed = !revealed }
                )

                PasswordField(
                    value = confirm,
                    onValueChange = { confirm = it },
                    label = "确认密码",
                    revealed = revealed,
                    onToggleReveal = { revealed = !revealed }
                )

                OptionDropdown(
                    label = "加密算法",
                    options = state.ciphers.map { it.name },
                    selected = cipher,
                    onSelected = { cipher = it }
                )

                OptionDropdown(
                    label = "哈希算法",
                    options = state.hashes.map { it.name },
                    selected = hash,
                    onSelected = { hash = it }
                )

                OutlinedTextField(
                    value = pimText,
                    onValueChange = { pimText = it.filter { c -> c.isDigit() } },
                    label = { Text("PIM（可选，留空使用默认值）") },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    singleLine = true
                )

                Row(verticalAlignment = Alignment.CenterVertically) {
                    Checkbox(checked = quick, onCheckedChange = { quick = it })
                    Text("快速格式化（不预先填充随机数据）")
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
                    name.isBlank() -> error = "请输入文件名"
                    size == null || size < 2 -> error = "大小至少为 2 MB"
                    password.isEmpty() -> error = "请输入密码"
                    password != confirm -> error = "两次输入的密码不一致"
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
            }) { Text("创建") }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text("取消") } }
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
                    contentDescription = if (revealed) "隐藏密码" else "显示密码"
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
                    label = "密码",
                    revealed = revealed,
                    onToggleReveal = { revealed = !revealed }
                )

                OutlinedTextField(
                    value = pimText,
                    onValueChange = { pimText = it.filter { c -> c.isDigit() } },
                    label = { Text("PIM（可选）") },
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                    singleLine = true
                )

                Row(verticalAlignment = Alignment.CenterVertically) {
                    Checkbox(checked = backup, onCheckedChange = { backup = it })
                    Text("使用备份头（主头损坏时尝试）")
                }
            }
        },
        confirmButton = {
            TextButton(onClick = {
                onConfirm(password.toCharArray(), pimText.toIntOrNull() ?: 0, backup)
            }) { Text("打开") }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text("取消") } }
    )
}

@Composable
private fun CreationProgressDialog(creation: CreationState, onAbort: () -> Unit) {
    val progress = creation.progress

    AlertDialog(
        onDismissRequest = {},
        title = { Text("正在创建 ${creation.name}") },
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
            TextButton(onClick = onAbort) { Text("中止") }
        }
    )
}

private fun stageLabel(stage: Int): String = when (stage) {
    CreateProgress.STAGE_NOT_STARTED -> "准备中"
    CreateProgress.STAGE_WRITING_DATA -> "正在写入数据"
    CreateProgress.STAGE_WRITING_BACKUP_HEADER -> "正在写入备份头"
    CreateProgress.STAGE_FLUSHING_DATA -> "正在落盘"
    CreateProgress.STAGE_FINISHED -> "已完成"
    CreateProgress.STAGE_ABORTED -> "已中止"
    CreateProgress.STAGE_ERROR -> "出错"
    else -> ""
}

// ---------------------------------------------------------------------------
// Browser
// ---------------------------------------------------------------------------

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun BrowserScreen(state: UiState, viewModel: VeraViewModel) {
    val browser = state.browser ?: return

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
                    Icon(Icons.Default.ArrowBack, contentDescription = "上一级")
                }
            },
            actions = {
                IconButton(onClick = viewModel::refreshDirectory) {
                    Icon(Icons.Default.Refresh, contentDescription = "刷新")
                }
                IconButton(onClick = viewModel::closeSession) {
                    Icon(Icons.Default.Lock, contentDescription = "关闭容器")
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
                        text = "${browser.fsInfo.type} · 容量 ${formatSize(browser.fsInfo.totalBytes)}",
                        style = MaterialTheme.typography.bodySmall
                    )
                    Text(
                        text = "卷大小 ${formatSize(browser.volumeInfo.size)} · 扇区 ${browser.volumeInfo.sectorSize} 字节",
                        style = MaterialTheme.typography.bodySmall
                    )
                    if (!state.rootBrowsing) {
                        Text(
                            text = "已向 SAF 提供当前卷。可点下方按钮打开系统文件界面；卷关闭后访问会结束。部分 MIUI 文件管理器可能不显示第三方 SAF 卷。",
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
                    Text("用系统文件界面浏览此卷")
                }
            }

            Spacer(modifier = Modifier.height(12.dp))

            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Button(
                    onClick = { showMkdir = true },
                    modifier = Modifier.weight(1f)
                ) {
                    Icon(Icons.Default.CreateNewFolder, contentDescription = null)
                    Spacer(modifier = Modifier.width(8.dp))
                    Text("新建目录")
                }

                OutlinedButton(
                    onClick = { importFileLauncher.launch(arrayOf("*/*")) },
                    modifier = Modifier.weight(1f)
                ) {
                    Icon(Icons.Default.FileUpload, contentDescription = null)
                    Spacer(modifier = Modifier.width(8.dp))
                    Text("导入文件")
                }
            }

            Spacer(modifier = Modifier.height(12.dp))

            if (browser.entries.isEmpty()) {
                Text("这个目录是空的", style = MaterialTheme.typography.bodyMedium)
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
                            onDelete = { viewModel.deleteEntry(entry) }
                        )
                    }
                }
            }
        }
    }

    if (showMkdir) {
        NameDialog(
            title = "新建目录",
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
            title = "重命名",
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
    onDelete: () -> Unit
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
                    Icon(Icons.Default.OpenInNew, contentDescription = "打开")
                }

                IconButton(onClick = onExport) {
                    Icon(Icons.Default.FileDownload, contentDescription = "导出")
                }
            }

            IconButton(onClick = onRename) {
                Icon(Icons.Default.DriveFileRenameOutline, contentDescription = "重命名")
            }

            IconButton(onClick = onDelete) {
                Icon(Icons.Default.Delete, contentDescription = "删除")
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
                label = { Text("名称") },
                singleLine = true
            )
        },
        confirmButton = {
            TextButton(
                onClick = { if (value.isNotBlank()) onConfirm(value.trim()) },
                enabled = value.isNotBlank()
            ) { Text("确定") }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text("取消") } }
    )
}

// ---------------------------------------------------------------------------
// Formatting helpers
// ---------------------------------------------------------------------------

private fun onOff(enabled: Boolean): String = if (enabled) "开" else "关"

/**
 * Only "could be encrypted" is worth highlighting: a plaintext filesystem is
 * a plain fact, and anything unreadable is a problem.
 */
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
