package io.github.make_the_snow_fall.snowvault.vc

import android.content.Context
import java.io.File

/**
 * Containers live in the app sandbox so that the native layer can open them by
 * path without needing storage permissions. External containers are imported
 * into this directory first.
 */
class ContainerStore(context: Context) {

    val directory: File = File(context.filesDir, "containers").apply { mkdirs() }

    fun list(): List<File> =
        directory.listFiles()
            ?.filter { it.isFile }
            ?.sortedBy { it.name.lowercase() }
            ?: emptyList()

    fun fileFor(name: String): File = File(directory, name)

    fun uniqueName(desired: String): String {
        val sanitized = desired.replace(Regex("[\\\\/:*?\"<>|]"), "_").ifBlank { "container.hc" }

        if (!File(directory, sanitized).exists()) return sanitized

        val base = sanitized.substringBeforeLast('.', sanitized)
        val extension = sanitized.substringAfterLast('.', "")

        for (index in 1..999) {
            val candidate = if (extension.isEmpty()) "$base ($index)" else "$base ($index).$extension"
            if (!File(directory, candidate).exists()) return candidate
        }

        return "$base-${System.currentTimeMillis()}"
    }

    fun delete(file: File): Boolean = file.delete()
}
