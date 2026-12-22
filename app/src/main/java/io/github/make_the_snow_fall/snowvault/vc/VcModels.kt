package io.github.make_the_snow_fall.snowvault.vc

import org.json.JSONArray
import org.json.JSONObject

/** Which hardware crypto paths the native core is actually using. */
data class AccelerationInfo(
    val aes: Boolean,
    val sha256: Boolean,
    val sha512: Boolean,
    val sha512SelfTestFailed: Boolean
) {
    companion object {
        fun fromJson(json: String): AccelerationInfo {
            val o = JSONObject(json)
            return AccelerationInfo(
                aes = o.optBoolean("aes"),
                sha256 = o.optBoolean("sha256"),
                sha512 = o.optBoolean("sha512"),
                sha512SelfTestFailed = o.optBoolean("sha512SelfTestFailed")
            )
        }
    }
}

/** Metadata of an opened VeraCrypt volume. */
data class VolumeInfo(
    val path: String,
    val size: Long,
    val hostSize: Long,
    val encryptedSize: Long,
    val sectorSize: Int,
    val type: String,
    val cipher: String,
    val kdf: String,
    val pim: Int,
    val headerCreationTime: Long,
    val volumeCreationTime: Long,
    val masterKeyVulnerable: Boolean,
    val protection: String,
    val version: String
) {
    companion object {
        fun fromJson(json: String): VolumeInfo {
            val o = JSONObject(json)
            return VolumeInfo(
                path = o.optString("path"),
                size = o.optLong("size"),
                hostSize = o.optLong("hostSize"),
                encryptedSize = o.optLong("encryptedSize"),
                sectorSize = o.optInt("sectorSize"),
                type = o.optString("type"),
                cipher = o.optString("cipher"),
                kdf = o.optString("kdf"),
                pim = o.optInt("pim"),
                headerCreationTime = o.optLong("headerCreationTime"),
                volumeCreationTime = o.optLong("volumeCreationTime"),
                masterKeyVulnerable = o.optBoolean("masterKeyVulnerable"),
                protection = o.optString("protection"),
                version = o.optString("version")
            )
        }
    }
}

/** Geometry of the FAT filesystem stored inside a volume. */
data class FsInfo(
    val type: String,
    val label: String,
    val bytesPerSector: Int,
    val sectorsPerCluster: Int,
    val clusterSize: Int,
    val totalClusters: Long,
    val totalBytes: Long,
    val freeBytes: Long,
    val readOnly: Boolean = false
) {
    companion object {
        fun fromJson(json: String): FsInfo {
            val o = JSONObject(json)
            return FsInfo(
                type = o.optString("type"),
                label = o.optString("label"),
                bytesPerSector = o.optInt("bytesPerSector"),
                sectorsPerCluster = o.optInt("sectorsPerCluster"),
                clusterSize = o.optInt("clusterSize"),
                totalClusters = o.optLong("totalClusters"),
                totalBytes = o.optLong("totalBytes"),
                freeBytes = o.optLong("freeBytes"),
                readOnly = o.optBoolean("readOnly")
            )
        }
    }
}

/** One entry of a directory inside a volume. */
data class FsEntry(
    val name: String,
    val isDirectory: Boolean,
    val isReadOnly: Boolean,
    val isHidden: Boolean,
    val isSystem: Boolean,
    val size: Long,
    val modified: Long,
    val created: Long
) {
    companion object {
        fun fromJson(o: JSONObject): FsEntry = FsEntry(
            name = o.optString("name"),
            isDirectory = o.optBoolean("directory"),
            isReadOnly = o.optBoolean("readOnly"),
            isHidden = o.optBoolean("hidden"),
            isSystem = o.optBoolean("system"),
            size = o.optLong("size"),
            modified = o.optLong("modified"),
            created = o.optLong("created")
        )

        fun listFromJson(json: String): List<FsEntry> {
            val array = JSONArray(json)
            val result = ArrayList<FsEntry>(array.length())
            for (i in 0 until array.length()) {
                result.add(fromJson(array.getJSONObject(i)))
            }
            return result
        }
    }
}

/** Encryption algorithm offered when creating a volume. */
data class CipherOption(
    val name: String,
    val deprecated: Boolean,
    val keySize: Int
) {
    companion object {
        fun listFromJson(json: String): List<CipherOption> {
            val array = JSONArray(json)
            val result = ArrayList<CipherOption>(array.length())
            for (i in 0 until array.length()) {
                val o = array.getJSONObject(i)
                result.add(
                    CipherOption(
                        name = o.optString("name"),
                        deprecated = o.optBoolean("deprecated"),
                        keySize = o.optInt("keySize")
                    )
                )
            }
            return result
        }
    }
}

/** Header key derivation function offered when creating a volume. */
data class HashOption(
    val name: String,
    val deprecated: Boolean,
    val argon2: Boolean,
    val defaultPim: Int
) {
    companion object {
        fun listFromJson(json: String): List<HashOption> {
            val array = JSONArray(json)
            val result = ArrayList<HashOption>(array.length())
            for (i in 0 until array.length()) {
                val o = array.getJSONObject(i)
                result.add(
                    HashOption(
                        name = o.optString("name"),
                        deprecated = o.optBoolean("deprecated"),
                        argon2 = o.optBoolean("argon2"),
                        defaultPim = o.optInt("defaultPim")
                    )
                )
            }
            return result
        }
    }
}

/** Progress of an in-flight volume creation. */
data class CreateProgress(
    val finished: Boolean,
    val stage: Int,
    val percent: Int,
    val sizeDone: Long,
    val totalSize: Long,
    val errorCode: Int,
    val errorMessage: String
) {
    companion object {
        const val STAGE_NOT_STARTED = 0
        const val STAGE_WRITING_DATA = 1
        const val STAGE_WRITING_BACKUP_HEADER = 2
        const val STAGE_FLUSHING_DATA = 3
        const val STAGE_FINISHED = 4
        const val STAGE_ABORTED = 5
        const val STAGE_ERROR = 6

        fun fromJson(json: String): CreateProgress {
            val o = JSONObject(json)
            return CreateProgress(
                finished = o.optBoolean("finished"),
                stage = o.optInt("stage"),
                percent = o.optInt("percent"),
                sizeDone = o.optLong("sizeDone"),
                totalSize = o.optLong("totalSize"),
                errorCode = o.optInt("errorCode"),
                errorMessage = o.optString("errorMessage")
            )
        }
    }
}
