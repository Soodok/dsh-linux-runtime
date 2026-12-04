package app.dsh.runtime

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files
import java.nio.file.StandardOpenOption
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class DesktopPaneTest {
    @get:Rule
    val temp = TemporaryFolder()

    @Test
    fun frameReaderWaitsForPublicationAndSkipsDuplicateSequences() {
        val file = temp.newFile()
        val rgba = byteArrayOf(10, 20, 30, -1, 40, 50, 60, -1)
        file.writeBytes(frame(0, 2, 1, rgba))
        DesktopFrameReader(file).use { reader ->
            assertNull(reader.poll())
            file.writeBytes(frame(-1, 2, 1, rgba))
            val image = checkNotNull(reader.poll())
            assertEquals(2, image.width)
            assertEquals(1, image.height)
            val received = ByteArray(rgba.size)
            image.pixels.duplicate().get(received)
            assertArrayEquals(rgba, received)
            assertNull(reader.poll())

            file.writeBytes(frame(0, 2, 1, rgba))
            assertNull(reader.poll())
            file.writeBytes(frame(-1, 2, 1, rgba))
            assertEquals(2, reader.poll()?.width)
        }
    }

    @Test
    fun frameReaderRejectsBadMagicOversizedAndTruncatedFrames() {
        val file = temp.newFile()
        val rgba = ByteArray(16)
        DesktopFrameReader(file).use { reader ->
            file.writeBytes(frame(1, 2, 2, rgba).also { it[0] = 0 })
            assertNull(reader.poll())
            file.writeBytes(frame(1, Int.MAX_VALUE, Int.MAX_VALUE, rgba))
            assertNull(reader.poll())
            file.writeBytes(frame(1, 8192, 8192, rgba))
            assertNull(reader.poll())
            file.writeBytes(frame(1, 2, 2, rgba.copyOf(15)))
            assertNull(reader.poll())
            file.writeBytes(frame(1, 2, 2, rgba))
            assertEquals(2, reader.poll()?.height)
            file.writeBytes(frame(1, 1, 4, rgba))
            assertEquals(4, reader.poll()?.height)
        }
    }

    @Test
    fun inputWriterContinuesTheExistingRingAndClearsOnlyItsOwnFlag() {
        val file = temp.newFile()
        val fixture = le(4128).apply {
            putInt(0, 0x54504E49)
            putInt(4, 255)
            putInt(8, 250)
            putInt(12, 256)
            putInt(16, 8)
        }
        file.writeBytes(fixture.array())
        checkNotNull(DesktopInputWriter.open(file)).use { writer ->
            assertEquals(9, readInt(file.readBytes(), 16))
            assertTrue(writer.push(1, 17, 23, 1))
            assertTrue(writer.push(2, 42, 51, 1))
            assertTrue(writer.push(3, 42, 51, 0))
        }
        val bytes = file.readBytes()
        assertEquals(258, readInt(bytes, 4))
        assertEquals(250, readInt(bytes, 8))
        assertEquals(8, readInt(bytes, 16))
        assertRecord(bytes, 255, 1, 17, 23, 1)
        assertRecord(bytes, 0, 2, 42, 51, 1)
        assertRecord(bytes, 1, 3, 42, 51, 0)
    }

    @Test
    fun inputWriterDoesNotCreateOrInitializeProducerFiles() {
        val file = temp.root.resolve("not-ready")
        assertNull(DesktopInputWriter.open(file))
        assertFalse(file.exists())
        file.writeBytes(ByteArray(4128))
        assertNull(DesktopInputWriter.open(file))
        assertEquals(0, readInt(file.readBytes(), 16))
        Files.newByteChannel(file.toPath(), StandardOpenOption.WRITE).use { it.truncate(0) }
        assertNull(DesktopInputWriter.open(file))
    }

    @Test
    fun viewportRejectsLetterboxPressesAndClampsAnActiveDrag() {
        val viewport = DesktopViewport.fit(300, 300, 600, 300)
        assertFalse(viewport.contains(150f, 74f))
        assertFalse(viewport.contains(150f, 225f))
        assertTrue(viewport.contains(150f, 75f))
        assertEquals(300, viewport.frameX(150f))
        assertEquals(150, viewport.frameY(150f))
        assertEquals(0, viewport.frameY(-20f))
        assertEquals(599, viewport.frameX(400f))
        assertEquals(299, viewport.frameY(400f))
    }

    @Test
    fun keyboardMappingKeepsAsciiAndMapsControlCharacters() {
        assertEquals(0x41, DesktopKeys.textKeysym('A'))
        assertEquals(0xff0d, DesktopKeys.textKeysym('\n'))
        assertEquals(0xff09, DesktopKeys.textKeysym('\t'))
        assertNull(DesktopKeys.textKeysym('\u4e2d'))
    }

    private fun frame(seq: Int, width: Int, height: Int, rgba: ByteArray): ByteArray =
        le(16 + rgba.size).putInt(0x4D415246).putInt(seq).putInt(width).putInt(height)
            .put(rgba).array()

    private fun assertRecord(bytes: ByteArray, slot: Int, vararg expected: Int) {
        val offset = 32 + slot * 16
        assertArrayEquals(expected, IntArray(4) { readInt(bytes, offset + it * 4) })
    }

    private fun readInt(bytes: ByteArray, offset: Int): Int =
        ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).getInt(offset)

    private fun le(size: Int): ByteBuffer = ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN)
}
