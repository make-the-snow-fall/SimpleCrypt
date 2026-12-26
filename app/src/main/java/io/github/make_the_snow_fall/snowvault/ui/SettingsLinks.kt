package io.github.make_the_snow_fall.snowvault.ui

import android.content.Intent
import android.content.ActivityNotFoundException
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import kotlinx.coroutines.delay
import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.basicMarquee
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import io.github.make_the_snow_fall.snowvault.R
import io.github.make_the_snow_fall.snowvault.SystemFilesActivity

@OptIn(ExperimentalFoundationApi::class)
@Composable
internal fun ActionLabel(id: Int) {
    Text(stringResource(id), modifier = Modifier.basicMarquee(iterations = Int.MAX_VALUE), maxLines = 1)
}

@Composable
internal fun SettingsAction(icon: ImageVector, label: Int, onClick: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().clickable(onClick = onClick).heightIn(min = 56.dp)
            .padding(horizontal = 16.dp, vertical = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(14.dp)
    ) {
        Icon(icon, null, tint = MaterialTheme.colorScheme.primary)
        Text(stringResource(label), Modifier.weight(1f), style = MaterialTheme.typography.bodyLarge)
        Icon(Icons.Outlined.ChevronRight, null, tint = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

@Composable
internal fun SystemFilesSettings() {
    val context = LocalContext.current
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    var pinned by remember { mutableStateOf(SystemFilesActivity.isPinned(context)) }
    var result by remember { mutableStateOf<Int?>(null) }
    var awaitingSettings by rememberSaveable { mutableStateOf(false) }
    var editorShown by rememberSaveable { mutableStateOf(false) }

    fun requestPin() {
        pinned = SystemFilesActivity.isPinned(context)
        if (!pinned) result = SystemFilesActivity.pin(context)
    }

    val permissions = rememberLauncherForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        if (awaitingSettings) {
            awaitingSettings = false
            requestPin()
        }
    }

    fun openPermissions(automatic: Boolean) {
        val editor = SystemFilesActivity.permissionEditor(context)
        val intents = if (automatic) listOfNotNull(editor)
            else listOfNotNull(editor, SystemFilesActivity.appSettings(context))
        for (intent in intents) {
            try {
                awaitingSettings = true
                permissions.launch(intent)
                if (intent == editor) Toast.makeText(context, R.string.pin_miui, Toast.LENGTH_LONG).show()
                return
            } catch (_: ActivityNotFoundException) {
                awaitingSettings = false
            } catch (_: SecurityException) {
                awaitingSettings = false
            }
        }
        if (automatic) requestPin() else result = R.string.pin_failed
    }

    DisposableEffect(lifecycle, context) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_RESUME) pinned = SystemFilesActivity.isPinned(context)
        }
        lifecycle.addObserver(observer)
        onDispose { lifecycle.removeObserver(observer) }
    }
    LaunchedEffect(result, pinned) {
        if (pinned) result = null
        else if (result == R.string.pin_requested) {
            // Some launchers show their confirmation without pausing the activity.
            repeat(10) {
                delay(1000)
                if (SystemFilesActivity.isPinned(context)) {
                    pinned = true
                    return@LaunchedEffect
                }
            }
        }
    }

    Column(Modifier.fillMaxWidth()) {
        SettingsAction(Icons.Outlined.FolderOpen, R.string.open_files) {
            context.startActivity(SystemFilesActivity.intent(context))
        }
        HorizontalDivider(Modifier.padding(start = 54.dp))
        if (pinned) {
            Row(Modifier.padding(16.dp), horizontalArrangement = Arrangement.spacedBy(14.dp)) {
                Icon(Icons.Outlined.CheckCircle, null, tint = MaterialTheme.colorScheme.primary)
                Text(stringResource(R.string.pin_done))
            }
        } else {
            SettingsAction(Icons.Outlined.AddToHomeScreen, R.string.pin_files) {
                if (!editorShown && SystemFilesActivity.permissionEditor(context) != null) {
                    editorShown = true
                    openPermissions(automatic = true)
                } else requestPin()
            }
        }
        Text(
            stringResource(result ?: R.string.files_hint),
            Modifier.padding(start = 54.dp, end = 16.dp, bottom = 12.dp),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant
        )
        if (!pinned && result != null) {
            SettingsAction(Icons.Outlined.Settings, R.string.pin_settings) {
                openPermissions(automatic = false)
            }
        }
    }
}

@Composable
internal fun NoticesPage(back: () -> Unit) {
    val context = LocalContext.current
    BackHandler(onBack = back)
    Column(
        Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(16.dp)
    ) {
        TextButton(onClick = back) { ActionLabel(R.string.back) }
        Text(stringResource(R.string.declarations), style = MaterialTheme.typography.headlineSmall)
        Text(stringResource(R.string.notice_text))
        OutlinedButton(onClick = {
            val url = Uri.parse("https://github.com/make-the-snow-fall/SnowVault")
            try {
                context.startActivity(Intent(Intent.ACTION_VIEW, url))
            } catch (_: android.content.ActivityNotFoundException) {
                Toast.makeText(context, url.toString(), Toast.LENGTH_LONG).show()
            }
        }, modifier = Modifier.fillMaxWidth()) { ActionLabel(R.string.project_page) }
    }
}
