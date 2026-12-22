package io.github.make_the_snow_fall.snowvault.ui

import android.content.Intent
import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.basicMarquee
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.Composable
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
internal fun SettingsLinks(onNotices: () -> Unit) {
    val context = LocalContext.current
    Card(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            val button = Modifier.fillMaxWidth().heightIn(min = 48.dp)
            OutlinedButton(
                onClick = { context.startActivity(SystemFilesActivity.intent(context)) },
                modifier = button
            ) { ActionLabel(R.string.open_files) }
            Button(onClick = { SystemFilesActivity.pin(context) }, modifier = button) {
                ActionLabel(R.string.pin_files)
            }
            Text(stringResource(R.string.files_hint), style = MaterialTheme.typography.bodySmall)
            TextButton(onClick = onNotices, modifier = button) { ActionLabel(R.string.declarations) }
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
