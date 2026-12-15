package com.lanhub.app

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.PixelFormat
import android.graphics.Rect
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.ImageReader
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.projection.MediaProjection
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.view.Surface
import java.io.ByteArrayOutputStream
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Hardware H.264 Annex-B (or optional JPEG) encoder for Android as Remote Host.
 */
class AndroidScreenEncoderHost(private val context: Context) {
    private val running = AtomicBoolean(false)
    private var codec: MediaCodec? = null
    private var virtualDisplay: VirtualDisplay? = null
    private var drainThread: Thread? = null
    private var imageReader: ImageReader? = null
    private var imageThread: HandlerThread? = null
    private var csdConfig: ByteArray? = null

    fun start(
        projection: MediaProjection,
        maxFps: Int,
        maxWidth: Int,
        bitrateKbps: Int,
        preferCodec: Int = 1,
        onFrame: (width: Int, height: Int, codec: Int, isKeyframe: Boolean, payload: ByteArray) -> Unit,
        onError: (String) -> Unit
    ) {
        stop()
        try {
            val dm = context.resources.displayMetrics
            val rawW = dm.widthPixels.coerceAtLeast(360)
            val rawH = dm.heightPixels.coerceAtLeast(360)
            val scale = if (rawW > maxWidth) maxWidth.toFloat() / rawW.toFloat() else 1.0f
            val encW = ((rawW * scale).toInt() and 0xFFFE).coerceAtLeast(360)
            val encH = ((rawH * scale).toInt() and 0xFFFE).coerceAtLeast(360)

            if (preferCodec == LanHubBridge.CODEC_JPEG) {
                startJpegCapture(projection, dm.densityDpi, encW, encH, maxFps.coerceIn(6, 15), onFrame)
                return
            }

            val fps = maxFps.coerceIn(10, 30)
            val bitrate = (bitrateKbps.coerceIn(500, 6000)) * 1000

            val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, encW, encH).apply {
                setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
                setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
                setInteger(MediaFormat.KEY_FRAME_RATE, fps)
                setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)
            }

            val encoder = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
            encoder.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            val inputSurface: Surface = encoder.createInputSurface()
            encoder.start()

            val vd = projection.createVirtualDisplay(
                "LanHubRemote",
                encW,
                encH,
                dm.densityDpi,
                DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
                inputSurface,
                null,
                null
            )

            codec = encoder
            virtualDisplay = vd
            csdConfig = null
            running.set(true)

            drainThread = Thread {
                val info = MediaCodec.BufferInfo()
                while (running.get()) {
                    try {
                        val outIndex = encoder.dequeueOutputBuffer(info, 25_000L)
                        if (outIndex >= 0) {
                            val outBuf = encoder.getOutputBuffer(outIndex)
                            if (outBuf != null && info.size > 0) {
                                outBuf.position(info.offset)
                                outBuf.limit(info.offset + info.size)
                                val frameBytes = ByteArray(info.size)
                                outBuf.get(frameBytes)

                                val isConfig = (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0
                                val isKey = (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0
                                if (isConfig) {
                                    csdConfig = frameBytes
                                } else {
                                    val payload = if (isKey && csdConfig != null) {
                                        val baos = ByteArrayOutputStream(csdConfig!!.size + frameBytes.size)
                                        baos.write(csdConfig!!)
                                        baos.write(frameBytes)
                                        baos.toByteArray()
                                    } else {
                                        frameBytes
                                    }
                                    onFrame(encW, encH, LanHubBridge.CODEC_H264_ANNEXB, isKey, payload)
                                }
                            }
                            encoder.releaseOutputBuffer(outIndex, false)
                        }
                    } catch (_: Exception) {
                        if (running.get()) break
                    }
                }
            }.apply {
                name = "LanHubH264Encoder"
                start()
            }
        } catch (e: Exception) {
            stop()
            onError("Android 录屏编码启动失败: ${e.message}")
        }
    }

    private fun startJpegCapture(
        projection: MediaProjection,
        densityDpi: Int,
        encW: Int,
        encH: Int,
        fps: Int,
        onFrame: (width: Int, height: Int, codec: Int, isKeyframe: Boolean, payload: ByteArray) -> Unit
    ) {
        val ht = HandlerThread("LanHubJpegCapture").apply { start() }
        val handler = Handler(ht.looper)
        val reader = ImageReader.newInstance(encW, encH, PixelFormat.RGBA_8888, 2)
        val minIntervalMs = (1000L / fps.coerceAtLeast(1)).coerceAtLeast(60L)
        var lastSentAt = 0L

        reader.setOnImageAvailableListener({ r ->
            val img = try { r.acquireLatestImage() } catch (_: Exception) { null } ?: return@setOnImageAvailableListener
            try {
                val now = System.currentTimeMillis()
                if (!running.get() || now - lastSentAt < minIntervalMs) return@setOnImageAvailableListener
                lastSentAt = now
                val plane = img.planes[0]
                val buf = plane.buffer
                val pixelStride = plane.pixelStride
                val rowStride = plane.rowStride
                val rowPadding = rowStride - pixelStride * encW
                val rawBmp = Bitmap.createBitmap(encW + rowPadding / pixelStride, encH, Bitmap.Config.ARGB_8888)
                rawBmp.copyPixelsFromBuffer(buf)
                val cropped = if (rowPadding > 0) Bitmap.createBitmap(rawBmp, 0, 0, encW, encH) else rawBmp
                val baos = ByteArrayOutputStream(32768)
                cropped.compress(Bitmap.CompressFormat.JPEG, 65, baos)
                if (cropped !== rawBmp) cropped.recycle()
                rawBmp.recycle()
                onFrame(encW, encH, LanHubBridge.CODEC_JPEG, true, baos.toByteArray())
            } catch (_: Exception) {
            } finally {
                img.close()
            }
        }, handler)

        val vd = projection.createVirtualDisplay(
            "LanHubRemoteJpeg",
            encW,
            encH,
            densityDpi,
            DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
            reader.surface,
            null,
            handler
        )
        imageThread = ht
        imageReader = reader
        virtualDisplay = vd
        running.set(true)
    }

    fun requestKeyframe() {
        try {
            val params = Bundle().apply {
                putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0)
            }
            codec?.setParameters(params)
        } catch (_: Exception) {
        }
    }

    fun stop() {
        running.set(false)
        try {
            drainThread?.join(400)
        } catch (_: Exception) {
        }
        drainThread = null
        try {
            virtualDisplay?.release()
        } catch (_: Exception) {
        }
        virtualDisplay = null
        try {
            imageReader?.close()
        } catch (_: Exception) {
        }
        imageReader = null
        try {
            imageThread?.quitSafely()
        } catch (_: Exception) {
        }
        imageThread = null
        try {
            codec?.stop()
            codec?.release()
        } catch (_: Exception) {
        }
        codec = null
        csdConfig = null
    }
}

/**
 * Hardware H.264 Annex-B + JPEG Canvas Surface decoder for Android as Remote Controller.
 */
class AndroidH264SurfaceDecoder {
    private val lock = Any()
    private var decoder: MediaCodec? = null
    private var surface: Surface? = null
    private var currentW: Int = 0
    private var currentH: Int = 0
    private var configured: Boolean = false

    fun attachSurface(s: Surface) {
        synchronized(lock) {
            surface = s
            configured = false
        }
    }

    fun detachSurface() {
        synchronized(lock) {
            releaseLocked()
            surface = null
        }
    }

    fun feedFrame(width: Int, height: Int, codec: Int, isKeyframe: Boolean, payload: ByteArray) {
        synchronized(lock) {
            val surf = surface ?: return
            if (!surf.isValid) return

            if (codec == LanHubBridge.CODEC_JPEG) {
                if (configured) releaseLocked()
                try {
                    val bmp = BitmapFactory.decodeByteArray(payload, 0, payload.size) ?: return
                    val canvas = surf.lockCanvas(null)
                    if (canvas != null) {
                        try {
                            canvas.drawBitmap(bmp, null, Rect(0, 0, canvas.width, canvas.height), null)
                        } finally {
                            surf.unlockCanvasAndPost(canvas)
                        }
                    }
                    bmp.recycle()
                } catch (_: Exception) {
                }
                return
            }

            if (!configured || width != currentW || height != currentH) {
                if (!isKeyframe) return // wait for first IDR frame with SPS/PPS
                releaseLocked()
                try {
                    val w = width.coerceAtLeast(16)
                    val h = height.coerceAtLeast(16)
                    val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, w, h)
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                        format.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                    }
                    val mc = MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
                    mc.configure(format, surf, null, 0)
                    mc.start()
                    decoder = mc
                    currentW = w
                    currentH = h
                    configured = true
                } catch (_: Exception) {
                    releaseLocked()
                    return
                }
            }

            val mc = decoder ?: return
            try {
                val inIdx = mc.dequeueInputBuffer(10_000L)
                if (inIdx >= 0) {
                    val inBuf = mc.getInputBuffer(inIdx)
                    if (inBuf != null) {
                        inBuf.clear()
                        inBuf.put(payload)
                        mc.queueInputBuffer(inIdx, 0, payload.size, System.nanoTime() / 1000L, 0)
                    }
                }
                val info = MediaCodec.BufferInfo()
                var outIdx = mc.dequeueOutputBuffer(info, 0L)
                while (outIdx >= 0) {
                    mc.releaseOutputBuffer(outIdx, true)
                    outIdx = mc.dequeueOutputBuffer(info, 0L)
                }
            } catch (_: Exception) {
                releaseLocked()
            }
        }
    }

    private fun releaseLocked() {
        configured = false
        try {
            decoder?.stop()
            decoder?.release()
        } catch (_: Exception) {
        }
        decoder = null
    }
}
