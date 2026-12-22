package io.github.make_the_snow_fall.snowvault.storage

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import android.util.Base64
import io.github.make_the_snow_fall.snowvault.BuildConfig
import io.github.make_the_snow_fall.snowvault.vc.VeraCryptSession
import java.io.Closeable
import java.util.UUID

internal object DocumentProviderContract {
    const val AUTHORITY = BuildConfig.APPLICATION_ID + ".documents"

    fun documentId(token: String, path: String): String {
        val encodedPath = Base64.encodeToString(
            path.toByteArray(Charsets.UTF_8),
            Base64.URL_SAFE or Base64.NO_WRAP or Base64.NO_PADDING
        )
        return "$token:$encodedPath"
    }
}

internal class ActiveVolume(
    val token: String,
    val session: VeraCryptSession,
    val label: String,
    val readOnly: Boolean
) {
    var leaseCount: Int = 0
        internal set
    var retired: Boolean = false
        internal set
}

internal class VolumeLease internal constructor(
    val volume: ActiveVolume,
    private val releaseAction: (ActiveVolume) -> Unit
) : Closeable {
    private var closed = false

    override fun close() {
        synchronized(this) {
            if (closed) return
            closed = true
        }
        releaseAction(volume)
    }
}

/**
 * Shares the currently unlocked user-space volume with SAF clients.
 *
 * A lease keeps its native session alive while a provider query or an opened
 * proxy file descriptor is using it. Closing/replacing the volume removes its
 * root immediately; outstanding descriptors drain before the session closes.
 */
internal object ActiveVolumeRegistry {
    private val lock = Any()
    private val volumesByToken = mutableMapOf<String, ActiveVolume>()
    private var active: ActiveVolume? = null
    private var appContext: Context? = null

    fun initialize(context: Context) {
        synchronized(lock) {
            appContext = context.applicationContext
        }
    }

    fun publish(context: Context, session: VeraCryptSession, label: String, readOnly: Boolean) {
        initialize(context)
        var closeAfterLock: VeraCryptSession? = null
        synchronized(lock) {
            active?.let { previous ->
                previous.retired = true
                if (previous.leaseCount == 0) {
                    volumesByToken.remove(previous.token)
                    closeAfterLock = previous.session
                }
            }

            val volume = ActiveVolume(
                token = UUID.randomUUID().toString(),
                session = session,
                label = label.ifBlank { "SnowVault volume" },
                readOnly = readOnly
            )
            volumesByToken[volume.token] = volume
            active = volume
        }
        closeAfterLock?.let { runCatching { it.close() } }
        notifyRootsChanged()
    }

    /**
     * Retires [session]. Returns true when the caller must close it now.
     * If a file descriptor still holds a lease, its last release closes it.
     */
    fun retire(session: VeraCryptSession): Boolean {
        var closeNow = false
        var changed = false
        synchronized(lock) {
            val volume = volumesByToken.values.firstOrNull { it.session === session }
            if (volume == null) {
                closeNow = true
            } else if (!volume.retired) {
                changed = active === volume
                if (changed) active = null
                volume.retired = true
                if (volume.leaseCount == 0) {
                    volumesByToken.remove(volume.token)
                    closeNow = true
                }
            }
        }
        if (changed) notifyRootsChanged()
        return closeNow
    }

    fun acquireActive(): VolumeLease? = synchronized(lock) {
        active?.takeUnless { it.retired }?.let(::leaseLocked)
    }

    fun activeTreeUri(): Uri? = synchronized(lock) {
        active?.takeUnless { it.retired }?.let { volume ->
            DocumentsContract.buildTreeDocumentUri(
                DocumentProviderContract.AUTHORITY,
                DocumentProviderContract.documentId(volume.token, "/")
            )
        }
    }

    fun acquire(token: String): VolumeLease? = synchronized(lock) {
        active?.takeIf { !it.retired && it.token == token }?.let(::leaseLocked)
    }

    private fun leaseLocked(volume: ActiveVolume): VolumeLease {
        volume.leaseCount += 1
        return VolumeLease(volume, ::release)
    }

    private fun release(volume: ActiveVolume) {
        var closeAfterLock: VeraCryptSession? = null
        synchronized(lock) {
            if (volume.leaseCount > 0) volume.leaseCount -= 1
            if (volume.retired && volume.leaseCount == 0) {
                volumesByToken.remove(volume.token)
                closeAfterLock = volume.session
            }
        }
        closeAfterLock?.let { runCatching { it.close() } }
    }

    private fun notifyRootsChanged() {
        val context = synchronized(lock) { appContext } ?: return
        runCatching {
            context.contentResolver.notifyChange(
                DocumentsContract.buildRootsUri(DocumentProviderContract.AUTHORITY),
                null
            )
        }
    }
}
