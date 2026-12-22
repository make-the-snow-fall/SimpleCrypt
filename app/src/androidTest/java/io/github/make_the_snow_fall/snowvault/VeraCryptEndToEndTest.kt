package io.github.make_the_snow_fall.snowvault

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import io.github.make_the_snow_fall.snowvault.vc.VcException
import io.github.make_the_snow_fall.snowvault.vc.VeraCryptNative
import io.github.make_the_snow_fall.snowvault.vc.VeraCryptSession
import io.github.make_the_snow_fall.snowvault.vc.VolumeCreation
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/**
 * End-to-end exercise of the native VeraCrypt port: self test, container
 * creation, header decryption and the FAT filesystem on top of it.
 */
@RunWith(AndroidJUnit4::class)
class VeraCryptEndToEndTest {

    private lateinit var container: File

    @Before
    fun setUp() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        container = File(context.cacheDir, "instrumented-test.hc")
        container.delete()
    }

    @After
    fun tearDown() {
        container.delete()
    }

    @Test
    fun cryptoSelfTestPasses() {
        VeraCryptNative.nativeInit()
        VeraCryptNative.nativeSelfTest()
    }

    @Test
    fun wrongPasswordIsReported() {
        createContainer("right-password")

        try {
            VeraCryptSession.open(container.absolutePath, "wrong-password".toCharArray()).use {
                throw AssertionError("opening with a wrong password should have failed")
            }
        } catch (e: VcException) {
            assertTrue("expected a wrong-password error, got ${e.code}", e.isWrongPassword)
        }
    }

    @Test
    fun createOpenAndUseFilesystem() {
        createContainer("correct horse battery staple")

        VeraCryptSession.open(container.absolutePath, "correct horse battery staple".toCharArray())
            .use { session ->
                val info = session.info
                assertEquals("AES", info.cipher)
                assertEquals("HMAC-SHA-512", info.kdf)
                assertEquals("normal", info.type)
                assertTrue("data area should not be empty", info.size > 0)

                val fs = session.mount()
                assertTrue("filesystem should have a data area", fs.totalBytes > 0)

                assertTrue(session.list("/").isEmpty())

                session.mkdir("/docs")
                session.createFile("/docs/hello.txt")

                val payload = "Hello VeraCrypt!".toByteArray()
                session.write("/docs/hello.txt", 0, payload)

                assertEquals(payload.size.toLong(), session.stat("/docs/hello.txt").size)
                assertArrayEquals(payload, session.read("/docs/hello.txt", 0, payload.size))

                val entries = session.list("/docs")
                assertEquals(1, entries.size)
                assertEquals("hello.txt", entries[0].name)
                assertFalse(entries[0].isDirectory)

                session.rename("/docs/hello.txt", "/docs/renamed.txt")
                assertTrue(session.exists("/docs/renamed.txt"))
                assertFalse(session.exists("/docs/hello.txt"))

                // Long file names must survive a round trip through the LFN slots.
                val longName = "a-very-long-file-name-that-does-not-fit-8-3.txt"
                session.createFile("/docs/$longName")
                assertTrue(session.exists("/docs/$longName"))
                assertTrue(session.list("/docs").any { it.name == longName })

                session.delete("/docs", recursive = true)
                assertFalse(session.exists("/docs"))

                session.flush()
            }
    }

    @Test
    fun largeFileRoundTrip() {
        createContainer("large file password")

        VeraCryptSession.open(container.absolutePath, "large file password".toCharArray())
            .use { session ->
                session.mount()

                val size = 3 * 1024 * 1024 + 123
                val payload = ByteArray(size) { (it % 251).toByte() }

                session.createFile("/blob.bin")

                var offset = 0
                while (offset < size) {
                    val chunk = minOf(64 * 1024, size - offset)
                    session.write("/blob.bin", offset.toLong(), payload.copyOfRange(offset, offset + chunk))
                    offset += chunk
                }

                assertEquals(size.toLong(), session.stat("/blob.bin").size)

                val readBack = ByteArray(size)
                var read = 0
                while (read < size) {
                    val chunk = session.read("/blob.bin", read.toLong(), minOf(64 * 1024, size - read))
                    if (chunk.isEmpty()) break
                    chunk.copyInto(readBack, read)
                    read += chunk.size
                }

                assertEquals(size, read)
                assertArrayEquals(payload, readBack)

                session.flush()
            }
    }

    @Test
    fun rawBackendMatchesOfficialVolume() {
        createContainer("raw backend password")

        // Write through the upstream VeraCrypt::Volume path.
        VeraCryptSession.open(container.absolutePath, "raw backend password".toCharArray())
            .use { session ->
                session.mount()
                session.createFile("/marker.txt")
                session.write("/marker.txt", 0, "written-by-official".toByteArray())
                session.flush()
            }

        // Read it back through the raw block device backend, then write with it.
        VeraCryptSession.openRawFile(container.absolutePath, "raw backend password".toCharArray())
            .use { session ->
                assertEquals("AES", session.info.cipher)
                assertEquals("HMAC-SHA-512", session.info.kdf)

                session.mount()

                assertEquals("written-by-official", String(session.read("/marker.txt", 0, 64)))

                session.createFile("/from-raw.txt")
                session.write("/from-raw.txt", 0, "written-by-raw".toByteArray())
                session.flush()
            }

        // The upstream path must see what the raw backend wrote.
        VeraCryptSession.open(container.absolutePath, "raw backend password".toCharArray())
            .use { session ->
                session.mount()
                assertEquals("written-by-raw", String(session.read("/from-raw.txt", 0, 64)))
            }
    }

    @Test
    fun rawBackendRejectsWrongPassword() {
        createContainer("raw-right")

        try {
            VeraCryptSession.openRawFile(container.absolutePath, "raw-wrong".toCharArray()).use {
                throw AssertionError("opening with a wrong password should have failed")
            }
        } catch (e: VcException) {
            assertTrue("expected a wrong-password error, got ${e.code}", e.isWrongPassword)
        }
    }

    private fun createContainer(password: String) {
        val sizeBytes = 8L * 1024 * 1024

        VolumeCreation.start(
            path = container.absolutePath,
            sizeBytes = sizeBytes,
            password = password.toCharArray(),
            pim = 0,
            cipher = "AES",
            hash = "HMAC-SHA-512",
            quick = true
        ).use { creation ->
            var progress = creation.progress()
            var attempts = 0

            while (!progress.finished && attempts++ < 600) {
                Thread.sleep(100)
                progress = creation.progress()
            }

            creation.await()
        }

        assertTrue("container file should exist", container.exists())
        assertTrue("container file should not be empty", container.length() > 0)
    }
}
