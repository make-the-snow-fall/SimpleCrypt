package io.github.make_the_snow_fall.snowvault.usb

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.charset.StandardCharsets
import kotlin.math.ln

/** One partition as described by an MBR or GPT partition table. */
data class PartitionInfo(
    val index: Int,
    val scheme: String,
    val typeId: String,
    val typeName: String,
    val startLba: Long,
    val sectorCount: Long,
    val blockSize: Int,
    val name: String?
) {
    val sizeBytes: Long get() = sectorCount * blockSize
}

/**
 * Reads the partition table of a block device.
 *
 * An empty result means the device has no partition table, which is the normal
 * layout for a VeraCrypt volume that encrypts the whole device.
 */
object PartitionTable {

    /** Sector access, so the parser can be tested without real hardware. */
    fun interface SectorReader {
        fun read(lba: Long, count: Int): ByteArray
    }

    private const val MBR_SIGNATURE_OFFSET = 510
    private const val MBR_ENTRY_OFFSET = 446
    private const val MBR_ENTRY_SIZE = 16
    private const val MBR_PARTITION_COUNT = 4

    private const val PROTECTIVE_MBR_TYPE = 0xEE
    private val EXTENDED_TYPES = setOf(0x05, 0x0F, 0x85)

    private const val GPT_HEADER_LBA = 1L
    private const val GPT_ENTRY_COUNT_OFFSET = 80
    private const val GPT_ENTRY_LBA_OFFSET = 72
    private const val GPT_ENTRY_SIZE_OFFSET = 84
    private const val GPT_FIRST_LBA_OFFSET = 32
    private const val GPT_LAST_LBA_OFFSET = 40
    private const val GPT_NAME_OFFSET = 56
    private const val GPT_NAME_LENGTH = 72

    // Guard against corrupted or hostile headers.
    private const val MAX_GPT_ENTRIES = 128
    private const val MAX_GPT_ENTRY_SIZE = 4096

    private val GPT_TYPE_NAMES = mapOf(
        "C12A7328-F81F-11D2-BA4B-00A0C93EC93B" to "EFI 系统分区",
        "21686148-6449-6E6F-744E-656564454649" to "BIOS 引导分区",
        "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7" to "Microsoft 基本数据",
        "0FC63DAF-8483-4772-8E79-3D69D8477DE4" to "Linux 文件系统",
        "933AC7E1-2EB4-4F13-B844-0E14E2AEF915" to "Linux /home"
    )

    /** Reads the partition table of an already opened USB storage device. */
    fun read(storage: UsbMassStorage): List<PartitionInfo> =
        parse(storage.blockSize) { lba, count -> storage.readSectors(lba, count) }

    /**
     * Parses the partition table using [reader] for sector access. [blockSize]
     * must be the logical block size reported by the device.
     */
    fun parse(blockSize: Int, reader: SectorReader): List<PartitionInfo> {
        val firstSector = reader.read(0, 1)

        if (!hasMbrSignature(firstSector)) {
            return emptyList()
        }

        // A protective MBR means the real table is GPT.
        if (isProtectiveMbr(firstSector)) {
            val gpt = readGpt(blockSize, reader)
            if (gpt.isNotEmpty()) return gpt
        }

        return readMbr(firstSector, blockSize)
    }

    private fun hasMbrSignature(sector: ByteArray): Boolean =
        sector.size > MBR_SIGNATURE_OFFSET + 1 &&
            sector[MBR_SIGNATURE_OFFSET] == 0x55.toByte() &&
            sector[MBR_SIGNATURE_OFFSET + 1] == 0xAA.toByte()

    private fun isProtectiveMbr(sector: ByteArray): Boolean {
        for (index in 0 until MBR_PARTITION_COUNT) {
            val base = MBR_ENTRY_OFFSET + index * MBR_ENTRY_SIZE
            val type = sector[base + 4].toInt() and 0xFF

            if (type == PROTECTIVE_MBR_TYPE) return true
        }

        return false
    }

    private fun readMbr(sector: ByteArray, blockSize: Int): List<PartitionInfo> {
        val partitions = mutableListOf<PartitionInfo>()

        for (index in 0 until MBR_PARTITION_COUNT) {
            val base = MBR_ENTRY_OFFSET + index * MBR_ENTRY_SIZE
            val type = sector[base + 4].toInt() and 0xFF

            if (type == 0) continue

            val startLba = readLe32(sector, base + 8)
            val sectorCount = readLe32(sector, base + 12)

            if (sectorCount <= 0) continue

            partitions.add(
                PartitionInfo(
                    index = partitions.size + 1,
                    scheme = "MBR",
                    typeId = String.format("0x%02X", type),
                    typeName = mbrTypeName(type),
                    startLba = startLba,
                    sectorCount = sectorCount,
                    blockSize = blockSize,
                    name = null
                )
            )
        }

        return partitions
    }

    private fun readGpt(blockSize: Int, reader: SectorReader): List<PartitionInfo> {
        val header = reader.read(GPT_HEADER_LBA, 1)

        if (!hasGptSignature(header)) {
            return emptyList()
        }

        val entryLba = readLe64(header, GPT_ENTRY_LBA_OFFSET)
        val entryCount = readLe32(header, GPT_ENTRY_COUNT_OFFSET).toInt()
        val entrySize = readLe32(header, GPT_ENTRY_SIZE_OFFSET).toInt()

        if (entryCount <= 0 || entryCount > MAX_GPT_ENTRIES) return emptyList()
        if (entrySize <= 0 || entrySize > MAX_GPT_ENTRY_SIZE) return emptyList()
        if (entrySize < GPT_NAME_OFFSET + GPT_NAME_LENGTH) return emptyList()

        val entriesPerSector = blockSize / entrySize
        if (entriesPerSector <= 0) return emptyList()

        val sectorsToRead = (entryCount + entriesPerSector - 1) / entriesPerSector
        val table = reader.read(entryLba, sectorsToRead)

        val partitions = mutableListOf<PartitionInfo>()

        for (index in 0 until entryCount) {
            val base = index * entrySize
            if (base + entrySize > table.size) break

            if (isZeroGuid(table, base)) continue

            val firstLba = readLe64(table, base + GPT_FIRST_LBA_OFFSET)
            val lastLba = readLe64(table, base + GPT_LAST_LBA_OFFSET)

            if (lastLba < firstLba) continue

            val typeId = formatGuid(table, base)

            partitions.add(
                PartitionInfo(
                    index = partitions.size + 1,
                    scheme = "GPT",
                    typeId = typeId,
                    typeName = GPT_TYPE_NAMES[typeId] ?: "未知类型",
                    startLba = firstLba,
                    sectorCount = lastLba - firstLba + 1,
                    blockSize = blockSize,
                    name = readGptName(table, base)
                )
            )
        }

        return partitions
    }

    private fun hasGptSignature(header: ByteArray): Boolean {
        if (header.size < 8) return false

        val signature = "EFI PART".toByteArray(StandardCharsets.US_ASCII)

        for (index in signature.indices) {
            if (header[index] != signature[index]) return false
        }

        return true
    }

    private fun isZeroGuid(table: ByteArray, offset: Int): Boolean {
        for (index in 0 until 16) {
            if (table[offset + index].toInt() != 0) return false
        }

        return true
    }

    private fun readGptName(table: ByteArray, offset: Int): String? {
        val buffer = ByteBuffer.wrap(table, offset + GPT_NAME_OFFSET, GPT_NAME_LENGTH)
            .order(ByteOrder.LITTLE_ENDIAN)

        val characters = CharArray(GPT_NAME_LENGTH / 2)

        for (index in characters.indices) {
            val value = buffer.short.toInt() and 0xFFFF

            if (value == 0) {
                return if (index == 0) null else String(characters, 0, index)
            }

            characters[index] = value.toChar()
        }

        return String(characters)
    }

    private fun formatGuid(table: ByteArray, offset: Int): String {
        val data1 = readLe32(table, offset)
        val data2 = readLe16(table, offset + 4)
        val data3 = readLe16(table, offset + 6)

        val builder = StringBuilder()
        builder.append(String.format("%08X-%04X-%04X-", data1, data2, data3))

        for (index in 8 until 10) {
            builder.append(String.format("%02X", table[offset + index].toInt() and 0xFF))
        }

        builder.append('-')

        for (index in 10 until 16) {
            builder.append(String.format("%02X", table[offset + index].toInt() and 0xFF))
        }

        return builder.toString()
    }

    private fun mbrTypeName(type: Int): String = when (type) {
        0x07 -> "Windows NTFS/exFAT"
        0x0B, 0x0C -> "Windows FAT32"
        0x0E -> "Windows FAT16"
        0x83 -> "Linux"
        0x8E -> "Linux LVM"
        0xA5 -> "FreeBSD"
        0xAF -> "HFS/HFS+"
        in EXTENDED_TYPES -> "扩展分区（不支持）"
        else -> "未知类型"
    }

    private fun readLe16(data: ByteArray, offset: Int): Int =
        (data[offset].toInt() and 0xFF) or ((data[offset + 1].toInt() and 0xFF) shl 8)

    private fun readLe32(data: ByteArray, offset: Int): Long =
        (data[offset].toLong() and 0xFF) or
            ((data[offset + 1].toLong() and 0xFF) shl 8) or
            ((data[offset + 2].toLong() and 0xFF) shl 16) or
            ((data[offset + 3].toLong() and 0xFF) shl 24)

    private fun readLe64(data: ByteArray, offset: Int): Long {
        var value = 0L

        for (index in 7 downTo 0) {
            value = (value shl 8) or (data[offset + index].toLong() and 0xFF)
        }

        return value
    }

    // --- first-sector classification ---------------------------------------

    /** What the first sector of a partition looks like. */
    enum class PartitionContent {
        PlainFat,
        PlainExFat,
        PlainNtfs,
        LikelyEncrypted,
        NotEncrypted,
        Unknown
    }

    data class PartitionVerdict(
        val content: PartitionContent,
        val entropy: Double,
        val label: String
    )

    // A VeraCrypt header is indistinguishable from random data, so these
    // thresholds only separate "certainly not encrypted" from "could be".
    private const val HIGH_ENTROPY = 7.5
    private const val LOW_ENTROPY = 7.0

    /**
     * Classifies a partition from its first sector.
     *
     * This cannot prove that a partition is a VeraCrypt volume: without the
     * password, encrypted data and random data look identical, which is the
     * point of the design. It only rules out the alternatives - a plaintext
     * filesystem signature means the partition is definitely not encrypted,
     * and low entropy means it cannot be either.
     */
    fun classify(boot: ByteArray): PartitionVerdict {
        if (boot.size < 512) {
            return PartitionVerdict(PartitionContent.Unknown, 0.0, "无法读取")
        }

        val oemName = ascii(boot, 3, 8)
        val fat32Name = ascii(boot, 82, 8)
        val fat16Name = ascii(boot, 54, 8)

        val plaintext = when {
            oemName == "NTFS    " -> PartitionContent.PlainNtfs
            oemName == "EXFAT   " -> PartitionContent.PlainExFat
            fat32Name.startsWith("FAT32") -> PartitionContent.PlainFat
            fat16Name.startsWith("FAT12") || fat16Name.startsWith("FAT16") ->
                PartitionContent.PlainFat
            else -> null
        }

        val entropy = shannonEntropy(boot)

        if (plaintext != null) {
            val name = when (plaintext) {
                PartitionContent.PlainNtfs -> "NTFS"
                PartitionContent.PlainExFat -> "exFAT"
                else -> "FAT"
            }
            return PartitionVerdict(plaintext, entropy, "$name，未加密")
        }

        return when {
            entropy >= HIGH_ENTROPY -> PartitionVerdict(
                PartitionContent.LikelyEncrypted,
                entropy,
                "可能是加密卷"
            )
            entropy < LOW_ENTROPY -> PartitionVerdict(
                PartitionContent.NotEncrypted,
                entropy,
                "无有效文件系统"
            )
            else -> PartitionVerdict(PartitionContent.Unknown, entropy, "未知内容")
        }
    }

    private fun ascii(data: ByteArray, offset: Int, length: Int): String =
        if (offset + length <= data.size) {
            String(data, offset, length, StandardCharsets.US_ASCII)
        } else {
            ""
        }

    private fun shannonEntropy(data: ByteArray): Double {
        val frequency = IntArray(256)

        for (byte in data) {
            frequency[byte.toInt() and 0xFF]++
        }

        var entropy = 0.0
        val size = data.size.toDouble()

        for (count in frequency) {
            if (count == 0) continue
            val probability = count / size
            entropy -= probability * (ln(probability) / ln(2.0))
        }

        return entropy
    }
}
