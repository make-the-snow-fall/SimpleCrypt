package io.github.make_the_snow_fall.snowvault.vc

import java.io.Closeable

/**
 * A volume creation running on a native worker thread.
 *
 * Call [await] to block until it finishes; it rethrows the failure as a
 * [VcException]. [close] releases the native task and must be called exactly
 * once, typically from a `use { }` block.
 */
class VolumeCreation private constructor(private var handle: Long) : Closeable {

    fun progress(): CreateProgress =
        CreateProgress.fromJson(VeraCryptNative.nativeCreateProgress(requireHandle()))

    /** Blocks until the creation finishes and rethrows any failure. */
    fun await() = VeraCryptNative.nativeCreateWait(requireHandle())

    fun abort() = VeraCryptNative.nativeCreateAbort(requireHandle())

    override fun close() {
        val h = handle
        if (h != 0L) {
            handle = 0L
            VeraCryptNative.nativeCreateRelease(h)
        }
    }

    private fun requireHandle(): Long {
        val h = handle
        if (h == 0L) {
            throw VcException(VcException.GENERIC, "the creation task has already been released")
        }
        return h
    }

    companion object {
        const val MIN_SIZE_BYTES = 2L * 1024 * 1024

        fun start(
            path: String,
            sizeBytes: Long,
            password: CharArray,
            pim: Int = 0,
            cipher: String,
            hash: String,
            quick: Boolean = false
        ): VolumeCreation {
            val bytes = VeraCryptSession.passwordToUtf8(password)
            try {
                VeraCryptNative.nativeInit()
                val handle = VeraCryptNative.nativeCreateVolume(
                    path,
                    sizeBytes,
                    bytes,
                    pim,
                    cipher,
                    hash,
                    quick
                )
                return VolumeCreation(handle)
            } finally {
                bytes.fill(0)
            }
        }
    }
}
