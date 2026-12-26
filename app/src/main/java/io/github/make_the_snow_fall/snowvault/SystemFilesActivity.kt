package io.github.make_the_snow_fall.snowvault

import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.ShortcutInfo
import android.content.pm.ShortcutManager
import android.graphics.drawable.Icon
import android.os.Bundle
import android.os.Build
import android.net.Uri
import android.provider.Settings
import android.widget.Toast

// A launcher invokes this activity even when the ROM hides the DocumentsUI launcher icon.
class SystemFilesActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (savedInstanceState != null) return
        val packages = listOf("com.google.android.documentsui", "com.android.documentsui")
        val targets = packages.flatMap { pkg ->
            listOf("com.android.documentsui.files.FilesActivity", "com.android.documentsui.LauncherActivity").map {
                Intent(Intent.ACTION_MAIN).setComponent(ComponentName(pkg, it))
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            }
        } + packages.map { Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).setPackage(it) } +
            Intent(Intent.ACTION_OPEN_DOCUMENT_TREE)

        for (target in targets) {
            try {
                if (target.action == Intent.ACTION_OPEN_DOCUMENT_TREE) {
                    // Keep the picker alive until the user returns. Discard any selected URI.
                    startActivityForResult(target, 1)
                } else {
                    startActivity(target)
                    finish()
                }
                return
            } catch (_: ActivityNotFoundException) {
                continue
            } catch (_: SecurityException) {
                continue
            }
        }
        Toast.makeText(this, R.string.files_unavailable, Toast.LENGTH_LONG).show()
        finish()
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        finish()
    }

    companion object {
        fun intent(context: Context) =
            Intent(context, SystemFilesActivity::class.java).setAction(Intent.ACTION_VIEW)

        private const val ID = "system_files"

        fun isPinned(context: Context): Boolean = try {
            context.getSystemService(ShortcutManager::class.java)
                ?.pinnedShortcuts?.any { it.id == ID } == true
        } catch (_: IllegalStateException) {
            false
        } catch (_: SecurityException) {
            false
        }

        fun permissionEditor(context: Context): Intent? {
            val brand = Build.BRAND.lowercase()
            if (!Build.MANUFACTURER.equals("Xiaomi", true) && brand !in listOf("xiaomi", "redmi", "poco")) {
                return null
            }
            return Intent("miui.intent.action.APP_PERM_EDITOR")
                .setPackage("com.miui.securitycenter")
                .putExtra("extra_pkgname", context.packageName)
        }

        fun appSettings(context: Context) = Intent(
            Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
            Uri.fromParts("package", context.packageName, null)
        )

        // A positive return acknowledges the request. Only pinnedShortcuts confirms the pin.
        fun pin(context: Context): Int {
            return try {
                val manager = context.getSystemService(ShortcutManager::class.java)
                if (manager == null || !manager.isRequestPinShortcutSupported) {
                    return R.string.pin_unsupported
                }
                val shortcut = ShortcutInfo.Builder(context, ID)
                    .setShortLabel(context.getString(R.string.system_files))
                    .setIcon(Icon.createWithResource(context, R.drawable.ic_files_shortcut))
                    .setIntent(intent(context))
                    .build()
                if (manager.requestPinShortcut(shortcut, null)) R.string.pin_requested
                else R.string.pin_failed
            } catch (_: IllegalStateException) {
                R.string.pin_failed
            } catch (_: SecurityException) {
                R.string.pin_failed
            }
        }
    }
}
