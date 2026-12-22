package io.github.make_the_snow_fall.snowvault.vc

import java.io.IOException

/**
 * Thrown by the native layer. [code] is stable and can be used to react to
 * specific failures; [message] is only meant for logs and the UI.
 */
class VcException(val code: Int, message: String) : IOException(message) {

    val isWrongPassword: Boolean get() = code == WRONG_PASSWORD

    companion object {
        const val GENERIC = 1
        const val WRONG_PASSWORD = 2
        const val NOT_A_VOLUME = 3
        const val IO = 4
        const val UNSUPPORTED = 5
        const val INVALID_ARGUMENT = 6
        const val NOT_MOUNTED = 7
        const val NOT_FOUND = 8
        const val ALREADY_EXISTS = 9
        const val NO_SPACE = 10
        const val ABORTED = 11
        const val NTFS_DRIVER_UNAVAILABLE = 13
    }
}
