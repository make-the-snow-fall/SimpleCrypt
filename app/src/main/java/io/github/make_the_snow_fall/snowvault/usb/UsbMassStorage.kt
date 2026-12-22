package io.github.make_the_snow_fall.snowvault.usb

import android.content.Context
import io.github.make_the_snow_fall.snowvault.AppLanguageManager
import io.github.make_the_snow_fall.snowvault.R
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbEndpoint
import android.hardware.usb.UsbInterface
import android.hardware.usb.UsbManager
import android.util.Log
import io.github.make_the_snow_fall.snowvault.BuildConfig
import java.io.Closeable
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Minimal USB Mass Storage (Bulk-Only Transport) driver.
 *
 * Android exposes USB storage through UsbManager, which gives us the bulk
 * endpoints but no block device, so the SCSI layer is implemented here. This is
 * what makes it possible to read a VeraCrypt volume that encrypts a whole USB
 * stick without root: the volume header and data area are addressed by LBA.
 *
 * Only the commands needed by the volume backend are implemented:
 * TEST UNIT READY, INQUIRY, READ CAPACITY(10), READ(10) and WRITE(10).
 */
class UsbMassStorage private constructor(
    private val connection: UsbDeviceConnection,
    private val inEndpoint: UsbEndpoint,
    private val outEndpoint: UsbEndpoint,
    private val lun: Int
) : Closeable {

    /** Size of one logical block in bytes, as reported by the device. */
    var blockSize: Int = 0
        private set

    /** Number of logical blocks. */
    var blockCount: Long = 0
        private set

    val capacity: Long get() = blockCount * blockSize

    private var tag: Int = 1
    private val cswBuffer = ByteArray(CSW_LENGTH)

    init {
        testUnitReady()
        readCapacity()
    }

    fun readSectors(lba: Long, count: Int): ByteArray {
        require(count > 0) { "count must be positive" }
        require(count <= MAX_SECTORS_PER_COMMAND) { "too many sectors in one command" }
        require(lba + count <= blockCount) { "read beyond the end of the device" }

        val length = count * blockSize
        val command = ByteArray(16)
        command[0] = SCSI_READ_10.toByte()
        putInt32(command, 2, lba)
        putInt16(command, 7, count)

        val data = ByteArray(length)
        transfer(command, length, data, deviceToHost = true)
        return data
    }

    fun writeSectors(lba: Long, data: ByteArray) {
        require(data.isNotEmpty()) { "data must not be empty" }
        require(data.size % blockSize == 0) { "data must be a multiple of the block size" }

        val count = data.size / blockSize
        require(count <= MAX_SECTORS_PER_COMMAND) { "too many sectors in one command" }
        require(lba + count <= blockCount) { "write beyond the end of the device" }

        val command = ByteArray(16)
        command[0] = SCSI_WRITE_10.toByte()
        putInt32(command, 2, lba)
        putInt16(command, 7, count)

        transfer(command, data.size, data, deviceToHost = false)
    }

    private fun testUnitReady() {
        val command = ByteArray(16)
        command[0] = SCSI_TEST_UNIT_READY.toByte()
        transfer(command, 0, null, deviceToHost = false)
    }

    private fun readCapacity() {
        val command = ByteArray(16)
        command[0] = SCSI_READ_CAPACITY_10.toByte()

        val response = ByteArray(8)
        transfer(command, response.size, response, deviceToHost = true)

        val buffer = ByteBuffer.wrap(response).order(ByteOrder.BIG_ENDIAN)
        val lastLba = buffer.int.toLong() and 0xFFFFFFFFL
        val size = buffer.int

        if (size <= 0 || size % 512 != 0) {
            throw IOException("unsupported block size reported by the device: $size")
        }

        blockSize = size
        blockCount = lastLba + 1
    }

    /**
     * Runs one BOT transaction: Command Block Wrapper, optional data phase and
     * Command Status Wrapper. The data phase is split into chunks because
     * Android limits the size of a single bulk transfer.
     */
    private fun transfer(command: ByteArray, dataLength: Int, data: ByteArray?, deviceToHost: Boolean) {
        val currentTag = tag++
        val cbw = buildCommandBlockWrapper(currentTag, dataLength, command, deviceToHost)

        val t0 = System.nanoTime()
        bulkWrite(cbw, 0, cbw.size)
        val t1 = System.nanoTime()

        if (dataLength > 0 && data != null) {
            var done = 0

            while (done < dataLength) {
                val chunk = minOf(MAX_TRANSFER, dataLength - done)

                if (deviceToHost) {
                    val transferred = bulkRead(data, done, chunk)
                    if (transferred <= 0) {
                        throw IOException("bulk read failed at offset $done")
                    }
                    done += transferred
                } else {
                    val transferred = bulkWrite(data, done, chunk)
                    if (transferred <= 0) {
                        throw IOException("bulk write failed at offset $done")
                    }
                    done += transferred
                }
            }
        }

        val t2 = System.nanoTime()
        readCommandStatusWrapper(currentTag)
        val t3 = System.nanoTime()

        // Per-phase timing so a slow open can be attributed to the command
        // wrapper, the data phase or the status wrapper. Debug builds only.
        if (BuildConfig.DEBUG) {
            Log.i(
                "VeraCrypt",
                "scsi cmd=0x%02x len=%d: cbw=%.1f ms data=%.1f ms csw=%.1f ms total=%.1f ms".format(
                    command[0].toInt() and 0xFF,
                    dataLength,
                    (t1 - t0) / 1_000_000.0,
                    (t2 - t1) / 1_000_000.0,
                    (t3 - t2) / 1_000_000.0,
                    (t3 - t0) / 1_000_000.0
                )
            )
        }
    }

    private fun buildCommandBlockWrapper(
        tagValue: Int,
        dataLength: Int,
        command: ByteArray,
        deviceToHost: Boolean
    ): ByteArray {
        val cbw = ByteArray(CBW_LENGTH)
        val buffer = ByteBuffer.wrap(cbw).order(ByteOrder.LITTLE_ENDIAN)

        buffer.putInt(CBW_SIGNATURE)
        buffer.putInt(tagValue)
        buffer.putInt(dataLength)
        buffer.put((if (deviceToHost) 0x80 else 0x00).toByte())
        buffer.put(lun.toByte())
        buffer.put(command.size.coerceAtMost(16).toByte())
        buffer.put(command.copyOf(16))

        return cbw
    }

    private fun readCommandStatusWrapper(expectedTag: Int) {
        var received = 0

        while (received < CSW_LENGTH) {
            val count = connection.bulkTransfer(
                inEndpoint,
                cswBuffer,
                received,
                CSW_LENGTH - received,
                TIMEOUT_MS
            )

            if (count <= 0) {
                throw IOException("failed to read the command status wrapper")
            }

            received += count
        }

        val buffer = ByteBuffer.wrap(cswBuffer).order(ByteOrder.LITTLE_ENDIAN)
        val signature = buffer.int
        val actualTag = buffer.int
        buffer.int // data residue
        val status = buffer.get().toInt() and 0xFF

        if (signature != CSW_SIGNATURE) {
            throw IOException("bad command status wrapper signature")
        }

        if (actualTag != expectedTag) {
            throw IOException("command status wrapper tag mismatch")
        }

        if (status != 0) {
            throw IOException("the device reported command status $status")
        }
    }

    private fun bulkWrite(data: ByteArray, offset: Int, length: Int): Int {
        val buffer = data.copyOfRange(offset, offset + length)
        return connection.bulkTransfer(outEndpoint, buffer, buffer.size, TIMEOUT_MS)
    }

    private fun bulkRead(destination: ByteArray, offset: Int, length: Int): Int {
        val buffer = ByteArray(length)
        val transferred = connection.bulkTransfer(inEndpoint, buffer, buffer.size, TIMEOUT_MS)

        if (transferred > 0) {
            System.arraycopy(buffer, 0, destination, offset, transferred)
        }

        return transferred
    }

    override fun close() {
        try {
            connection.releaseInterface(claimedInterface!!)
        } catch (_: Exception) {
            // Releasing is best effort.
        }

        connection.close()
    }

    private var claimedInterface: UsbInterface? = null

    companion object {
        private const val CBW_SIGNATURE = 0x43425355
        private const val CSW_SIGNATURE = 0x53425355
        private const val CBW_LENGTH = 31
        private const val CSW_LENGTH = 13
        private const val TIMEOUT_MS = 5000

        // Largest payload handed to one bulkTransfer. The data phase of a SCSI
        // command is split into chunks of this size, because BOT explicitly
        // allows it. 64 KiB keeps a full 64-sector read in a single transfer
        // instead of eight, which removes most of the per-transfer overhead;
        // the kernel limit is far above this.
        private const val MAX_TRANSFER = 65536

        // Upper bound for one SCSI command, which keeps the Java side buffers
        // small; the native layer splits larger requests into several commands.
        private const val MAX_SECTORS_PER_COMMAND = 64

        private const val SCSI_TEST_UNIT_READY = 0x00
        private const val SCSI_READ_CAPACITY_10 = 0x25
        private const val SCSI_READ_10 = 0x28
        private const val SCSI_WRITE_10 = 0x2A

        private const val USB_CLASS_MASS_STORAGE = 0x08
        private const val USB_PROTOCOL_BULK_ONLY = 0x50

        /** Devices that expose a Bulk-Only Transport mass storage interface. */
        fun listDevices(context: Context): List<UsbDevice> {
            val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager

            return manager.deviceList.values.filter { findInterface(it) != null }
        }

        fun hasPermission(context: Context, device: UsbDevice): Boolean {
            val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager
            return manager.hasPermission(device)
        }

        fun open(context: Context, device: UsbDevice, lun: Int = 0): UsbMassStorage {
            val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager

            if (!manager.hasPermission(device)) {
                throw IOException("no permission to access the USB device")
            }

            val usbInterface = findInterface(device)
                ?: throw IOException("the device has no bulk-only mass storage interface")

            val connection = manager.openDevice(device)
                ?: throw IOException(AppLanguageManager.localizedContext(context).getString(R.string.usb_open_failed_eject_system))

            try {
                if (!connection.claimInterface(usbInterface, true)) {
                    throw IOException(AppLanguageManager.localizedContext(context).getString(R.string.usb_claim_failed_eject_system))
                }

                var inEndpoint: UsbEndpoint? = null
                var outEndpoint: UsbEndpoint? = null

                for (index in 0 until usbInterface.endpointCount) {
                    val endpoint = usbInterface.getEndpoint(index)

                    if (endpoint.type != UsbConstants.USB_ENDPOINT_XFER_BULK) continue

                    if (endpoint.direction == UsbConstants.USB_DIR_IN) {
                        inEndpoint = endpoint
                    } else {
                        outEndpoint = endpoint
                    }
                }

                if (inEndpoint == null || outEndpoint == null) {
                    throw IOException("the mass storage interface has no bulk endpoints")
                }

                val storage = UsbMassStorage(connection, inEndpoint, outEndpoint, lun)
                storage.claimedInterface = usbInterface
                return storage
            } catch (e: Exception) {
                connection.close()
                throw e
            }
        }

        private fun findInterface(device: UsbDevice): UsbInterface? {
            for (index in 0 until device.interfaceCount) {
                val candidate = device.getInterface(index)

                if (candidate.interfaceClass == USB_CLASS_MASS_STORAGE &&
                    candidate.interfaceProtocol == USB_PROTOCOL_BULK_ONLY
                ) {
                    return candidate
                }
            }

            return null
        }

        private fun putInt32(target: ByteArray, offset: Int, value: Long) {
            target[offset] = ((value shr 24) and 0xFF).toByte()
            target[offset + 1] = ((value shr 16) and 0xFF).toByte()
            target[offset + 2] = ((value shr 8) and 0xFF).toByte()
            target[offset + 3] = (value and 0xFF).toByte()
        }

        private fun putInt16(target: ByteArray, offset: Int, value: Int) {
            target[offset] = ((value shr 8) and 0xFF).toByte()
            target[offset + 1] = (value and 0xFF).toByte()
        }
    }
}
