package app.dsh.runtime

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.os.SystemClock
import android.text.InputType
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager
import java.io.Closeable
import java.io.File
import java.io.FileInputStream
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import java.nio.file.StandardOpenOption

/** Displays the X11 frame and sends one left-button gesture at a time. Use on the UI thread. */
class DesktopPane(context: Context) : View(context) {
    var onFirstFrame: (() -> Unit)? = null

    private val paint = Paint(Paint.FILTER_BITMAP_FLAG)
    private val destination = RectF()
    private var viewport: DesktopViewport? = null
    private var bitmap: Bitmap? = null
    private var frameFile: File? = null
    private var inputFile: File? = null
    private var frameReader: DesktopFrameReader? = null
    private var inputWriter: DesktopInputWriter? = null
    private var nextInputOpen = 0L
    private var polling = false
    private var firstFrameDrawn = false

    private var pointerId = NO_POINTER
    private var pointerX = 0
    private var pointerY = 0
    private var dragged = false

    init {
        isFocusableInTouchMode = true
        contentDescription = "Linux desktop"
    }

    fun showKeyboard() {
        if (inputWriter == null) return
        requestFocus()
        post {
            if (hasFocus()) context.getSystemService(InputMethodManager::class.java)
                .showSoftInput(this, InputMethodManager.SHOW_IMPLICIT)
        }
    }

    override fun onCheckIsTextEditor() = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        outAttrs.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI or EditorInfo.IME_FLAG_FORCE_ASCII
        return object : BaseInputConnection(this, false) {
            override fun commitText(text: CharSequence, newCursorPosition: Int): Boolean {
                text.take(128).forEach { DesktopKeys.textKeysym(it)?.let { symbol -> sendKey(symbol) } }
                return true
            }

            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                repeat(beforeLength.coerceIn(0, 128)) { sendKey(0xff08) }
                repeat(afterLength.coerceIn(0, 128)) { sendKey(0xffff) }
                return true
            }
        }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        val symbol = when (keyCode) {
            KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> 0xff0d
            KeyEvent.KEYCODE_DEL -> 0xff08
            KeyEvent.KEYCODE_FORWARD_DEL -> 0xffff
            KeyEvent.KEYCODE_TAB -> 0xff09
            KeyEvent.KEYCODE_ESCAPE -> 0xff1b
            KeyEvent.KEYCODE_DPAD_LEFT -> 0xff51
            KeyEvent.KEYCODE_DPAD_UP -> 0xff52
            KeyEvent.KEYCODE_DPAD_RIGHT -> 0xff53
            KeyEvent.KEYCODE_DPAD_DOWN -> 0xff54
            else -> {
                val printableMeta = event.metaState and (KeyEvent.META_SHIFT_MASK or KeyEvent.META_CAPS_LOCK_ON)
                val unicode = event.getUnicodeChar(printableMeta)
                if (unicode in 0x20..0x7e) unicode else return super.onKeyDown(keyCode, event)
            }
        }
        val modifiers = (if (event.isCtrlPressed) 1 else 0) or (if (event.isAltPressed) 2 else 0)
        return sendKey(symbol, modifiers) || super.onKeyDown(keyCode, event)
    }

    private fun sendKey(symbol: Int, modifiers: Int = 0): Boolean =
        inputWriter?.push(INPUT_KEY, symbol, 0, modifiers) == true

    private val notifyFirstFrame = Runnable { onFirstFrame?.invoke() }
    private val poll = object : Runnable {
        override fun run() {
            if (!polling) return
            readFrame()
            if (inputWriter == null && SystemClock.uptimeMillis() >= nextInputOpen) openInput()
            postDelayed(this, if (bitmap == null) WAIT_MS else POLL_MS)
        }
    }

    fun connect(frame: File, input: File) {
        disconnect()
        frameFile = frame
        inputFile = input
        updatePolling()
    }

    fun disconnect() {
        stopPolling()
        removeCallbacks(notifyFirstFrame)
        frameFile = null
        inputFile = null
        firstFrameDrawn = false
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        updatePolling()
    }

    override fun onDetachedFromWindow() {
        stopPolling()
        super.onDetachedFromWindow()
    }

    override fun onVisibilityChanged(changedView: View, visibility: Int) {
        super.onVisibilityChanged(changedView, visibility)
        updatePolling()
    }

    override fun onWindowVisibilityChanged(visibility: Int) {
        super.onWindowVisibilityChanged(visibility)
        updatePolling()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        updateViewport()
        updatePolling()
    }

    private fun updatePolling() {
        val visible = isAttachedToWindow && windowVisibility == VISIBLE && isShown
        if (!visible || frameFile == null || width <= 0 || height <= 0) {
            stopPolling()
        } else if (!polling) {
            polling = true
            post(poll)
        }
    }

    private fun stopPolling() {
        if (!polling) return
        polling = false
        removeCallbacks(poll)
        releasePointer()
        inputWriter?.close()
        inputWriter = null
        nextInputOpen = 0
        frameReader?.closeQuietly()
        frameReader = null
        bitmap = null
        updateViewport()
        invalidate()
    }

    private fun readFrame() {
        val file = frameFile ?: return
        val frame = try {
            val reader = frameReader ?: DesktopFrameReader(file).also { frameReader = it }
            reader.poll()
        } catch (_: IOException) {
            frameReader?.closeQuietly()
            frameReader = null
            null
        } ?: return

        val previous = bitmap
        val target = if (previous == null || previous.width != frame.width || previous.height != frame.height) {
            releasePointer()
            Bitmap.createBitmap(frame.width, frame.height, Bitmap.Config.ARGB_8888)
        } else {
            previous
        }
        target.copyPixelsFromBuffer(frame.pixels)
        if (target !== previous) {
            bitmap = target
            updateViewport()
        }
        postInvalidateOnAnimation()
    }

    private fun updateViewport() {
        val image = bitmap
        viewport = if (image != null && width > 0 && height > 0) {
            DesktopViewport.fit(width, height, image.width, image.height).also {
                destination.set(it.left, it.top, it.right, it.bottom)
            }
        } else {
            null
        }
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        canvas.drawColor(Color.BLACK)
        val image = bitmap ?: return
        if (viewport == null) return
        canvas.drawBitmap(image, null, destination, paint)
        if (!firstFrameDrawn) {
            firstFrameDrawn = true
            post(notifyFirstFrame)
        }
    }

    private fun openInput(): DesktopInputWriter? {
        val file = inputFile ?: return null
        nextInputOpen = SystemClock.uptimeMillis() + WAIT_MS
        return DesktopInputWriter.open(file).also { inputWriter = it }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        val area = viewport ?: return false
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                releasePointer()
                val x = event.x
                val y = event.y
                if (!area.contains(x, y)) return false
                val writer = inputWriter ?: openInput() ?: return false
                pointerX = area.frameX(x)
                pointerY = area.frameY(y)
                if (!writer.push(INPUT_DOWN, pointerX, pointerY, LEFT_BUTTON)) return false
                requestFocus()
                pointerId = event.getPointerId(0)
                dragged = false
                parent?.requestDisallowInterceptTouchEvent(true)
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                if (pointerId == NO_POINTER) return false
                val index = event.findPointerIndex(pointerId)
                if (index < 0) {
                    releasePointer()
                } else {
                    for (sample in 0 until event.historySize) {
                        movePointer(area, event.getHistoricalX(index, sample), event.getHistoricalY(index, sample))
                    }
                    movePointer(area, event.getX(index), event.getY(index))
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                if (pointerId == NO_POINTER) return false
                val index = event.actionIndex
                if (event.getPointerId(index) == pointerId) {
                    // inputd only updates the X pointer on DOWN and MOVE.
                    movePointer(area, event.getX(index), event.getY(index))
                    releasePointer()
                    if (!dragged) performClick()
                } else if (event.actionMasked == MotionEvent.ACTION_UP) {
                    releasePointer()
                }
            }
            MotionEvent.ACTION_CANCEL -> {
                if (pointerId == NO_POINTER) return false
                releasePointer()
            }
            else -> return pointerId != NO_POINTER
        }
        return true
    }

    private fun movePointer(area: DesktopViewport, x: Float, y: Float) {
        val frameX = area.frameX(x)
        val frameY = area.frameY(y)
        if (frameX == pointerX && frameY == pointerY) return
        if (inputWriter?.push(INPUT_MOVE, frameX, frameY, LEFT_BUTTON) == true) {
            pointerX = frameX
            pointerY = frameY
            dragged = true
        }
    }

    private fun releasePointer() {
        if (pointerId == NO_POINTER) return
        inputWriter?.push(INPUT_UP, pointerX, pointerY, 0)
        pointerId = NO_POINTER
        parent?.requestDisallowInterceptTouchEvent(false)
    }

    override fun performClick(): Boolean = super.performClick()

    private companion object {
        const val NO_POINTER = -1
        const val POLL_MS = 16L
        const val WAIT_MS = 100L
        const val INPUT_DOWN = 1
        const val INPUT_MOVE = 2
        const val INPUT_UP = 3
        const val INPUT_KEY = 4
        const val LEFT_BUTTON = 1
    }
}

internal object DesktopKeys {
    fun textKeysym(char: Char): Int? = when (char) {
        in ' '..'~' -> char.code
        '\n', '\r' -> 0xff0d
        '\t' -> 0xff09
        else -> null
    }
}

internal class DesktopFrameReader(file: File) : Closeable {
    class Frame(val width: Int, val height: Int, val pixels: ByteBuffer)

    private val channel = FileInputStream(file).channel
    private val header = ByteBuffer.allocateDirect(HEADER_BYTES).order(ByteOrder.LITTLE_ENDIAN)
    private var staging: Frame? = null
    private var lastWidth = 0
    private var lastHeight = 0
    private var lastSeq = 0

    fun poll(): Frame? {
        if (!readHeader()) return null
        val seq = header.getInt(4)
        if (seq == 0) {
            lastSeq = 0
            return null
        }
        val width = header.getInt(8)
        val height = header.getInt(12)
        if (seq == lastSeq && width == lastWidth && height == lastHeight) return null
        if (width !in 1..MAX_EDGE || height !in 1..MAX_EDGE) return null
        val pixelBytes = width.toLong() * height * 4
        if (pixelBytes > MAX_PIXEL_BYTES || channel.size() < HEADER_BYTES + pixelBytes) return null

        // Positional reads tolerate truncation and let us verify the header before touching the bitmap.
        val frame = staging?.takeIf { it.width == width && it.height == height }
            ?: Frame(width, height, ByteBuffer.allocateDirect(pixelBytes.toInt())).also { staging = it }
        frame.pixels.clear()
        if (!channel.readFully(frame.pixels, HEADER_BYTES.toLong())) return null
        if (!readHeader()) return null
        // The producer publishes seq after writing pixels, so this detects updates published during the copy.
        if (header.getInt(4) != seq || header.getInt(8) != width || header.getInt(12) != height) return null
        frame.pixels.flip()
        lastWidth = width
        lastHeight = height
        lastSeq = seq
        return frame
    }

    private fun readHeader(): Boolean {
        header.clear()
        return channel.readFully(header, 0) && header.getInt(0) == MAGIC
    }

    override fun close() = channel.close()

    private companion object {
        const val HEADER_BYTES = 16
        const val MAGIC = 0x4D415246
        const val MAX_EDGE = 8192
        const val MAX_PIXEL_BYTES = 32L * 1024 * 1024
    }
}

internal class DesktopInputWriter private constructor(
    private val channel: FileChannel,
    private var head: Int,
) : Closeable {
    private val word = ByteBuffer.allocateDirect(4).order(ByteOrder.LITTLE_ENDIAN)
    private val record = ByteBuffer.allocateDirect(ENTRY_BYTES).order(ByteOrder.LITTLE_ENDIAN)

    fun push(type: Int, x: Int, y: Int, buttons: Int): Boolean = try {
        if (channel.size() < TOTAL_BYTES) {
            false
        } else {
            val offset = HEADER_BYTES + (head and (CAPACITY - 1)) * ENTRY_BYTES
            record.clear()
            record.putInt(type).putInt(x).putInt(y).putInt(buttons)
            record.flip()
            channel.writeFully(record, offset.toLong())
            // Publish head only after the complete entry is visible to inputd.
            writeWord(HEAD_OFFSET.toLong(), head + 1)
            head += 1
            true
        }
    } catch (_: IOException) {
        false
    }

    private fun writeWord(offset: Long, value: Int) {
        word.clear()
        word.putInt(value)
        word.flip()
        channel.writeFully(word, offset)
    }

    override fun close() {
        try {
            word.clear()
            if (channel.readFully(word, FLAGS_OFFSET.toLong())) {
                writeWord(FLAGS_OFFSET.toLong(), word.getInt(0) and ATTACHED.inv())
            }
        } catch (_: IOException) {
            // The shared file may have been closed by the session owner.
        } finally {
            channel.closeQuietly()
        }
    }

    companion object {
        private const val MAGIC = 0x54504E49
        private const val CAPACITY = 256
        private const val HEADER_BYTES = 32
        private const val ENTRY_BYTES = 16
        private const val TOTAL_BYTES = (HEADER_BYTES + CAPACITY * ENTRY_BYTES).toLong()
        private const val HEAD_OFFSET = 4
        private const val CAPACITY_OFFSET = 12
        private const val FLAGS_OFFSET = 16
        private const val ATTACHED = 1

        fun open(file: File): DesktopInputWriter? {
            val channel = try {
                FileChannel.open(file.toPath(), StandardOpenOption.READ, StandardOpenOption.WRITE)
            } catch (_: IOException) {
                return null
            }
            var ready = false
            try {
                if (channel.size() < TOTAL_BYTES) return null
                val header = ByteBuffer.allocate(FLAGS_OFFSET + 4).order(ByteOrder.LITTLE_ENDIAN)
                if (!channel.readFully(header, 0) || header.getInt(0) != MAGIC ||
                    header.getInt(CAPACITY_OFFSET) != CAPACITY
                ) return null
                val writer = DesktopInputWriter(channel, header.getInt(HEAD_OFFSET))
                writer.writeWord(FLAGS_OFFSET.toLong(), header.getInt(FLAGS_OFFSET) or ATTACHED)
                ready = true
                return writer
            } catch (_: IOException) {
                return null
            } finally {
                if (!ready) channel.closeQuietly()
            }
        }
    }
}

internal class DesktopViewport private constructor(
    val left: Float,
    val top: Float,
    val right: Float,
    val bottom: Float,
    private val frameWidth: Int,
    private val frameHeight: Int,
) {
    fun contains(x: Float, y: Float): Boolean = x >= left && x < right && y >= top && y < bottom

    fun frameX(x: Float): Int =
        ((x - left) / (right - left) * frameWidth).toInt().coerceIn(0, frameWidth - 1)

    fun frameY(y: Float): Int =
        ((y - top) / (bottom - top) * frameHeight).toInt().coerceIn(0, frameHeight - 1)

    companion object {
        fun fit(width: Int, height: Int, frameWidth: Int, frameHeight: Int): DesktopViewport {
            val scale = minOf(width.toFloat() / frameWidth, height.toFloat() / frameHeight)
            val left = (width - frameWidth * scale) / 2f
            val top = (height - frameHeight * scale) / 2f
            return DesktopViewport(left, top, width - left, height - top, frameWidth, frameHeight)
        }
    }
}

private fun FileChannel.readFully(buffer: ByteBuffer, offset: Long): Boolean {
    var position = offset
    while (buffer.hasRemaining()) {
        val count = read(buffer, position)
        if (count <= 0) return false
        position += count
    }
    return true
}

private fun FileChannel.writeFully(buffer: ByteBuffer, offset: Long) {
    var position = offset
    while (buffer.hasRemaining()) {
        val count = write(buffer, position)
        if (count <= 0) throw IOException("Could not publish desktop input")
        position += count
    }
}

private fun Closeable.closeQuietly() {
    try {
        close()
    } catch (_: IOException) {
    }
}
