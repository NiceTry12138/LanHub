package com.lanhub.app

import android.accessibilityservice.AccessibilityService
import android.accessibilityservice.GestureDescription
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.graphics.Path
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.accessibility.AccessibilityEvent
import android.view.accessibility.AccessibilityNodeInfo
import org.json.JSONObject
import kotlin.math.hypot

class LanHubAccessibilityService : AccessibilityService() {
    companion object {
        @Volatile
        var instance: LanHubAccessibilityService? = null
            private set

        fun isEnabled(): Boolean = instance != null
    }

    private val mainHandler = Handler(Looper.getMainLooper())
    private var downX: Float = -1f
    private var downY: Float = -1f
    private var hasDown: Boolean = false
    private var lastScrollAtMs: Long = 0L

    override fun onServiceConnected() {
        super.onServiceConnected()
        instance = this
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) {
        // No background observation needed; only used for on-demand gesture/text injection
    }

    override fun onInterrupt() {
        // No-op
    }

    override fun onDestroy() {
        if (instance === this) instance = null
        super.onDestroy()
    }

    fun handleRemoteInput(json: String) {
        mainHandler.post { handleRemoteInputOnMain(json) }
    }

    private fun handleRemoteInputOnMain(json: String) {
        try {
            val obj = JSONObject(json)
            val kind = obj.optString("kind")
            val dm = resources.displayMetrics
            val screenW = dm.widthPixels.toFloat().coerceAtLeast(1f)
            val screenH = dm.heightPixels.toFloat().coerceAtLeast(1f)

            when (kind) {
                "pointer" -> {
                    val action = obj.optString("action")
                    val nx = obj.optDouble("nx", 0.5).coerceIn(0.0, 1.0).toFloat()
                    val ny = obj.optDouble("ny", 0.5).coerceIn(0.0, 1.0).toFloat()
                    val x = nx * screenW
                    val y = ny * screenH

                    when (action) {
                        "down" -> {
                            downX = x
                            downY = y
                            hasDown = true
                        }
                        "up" -> {
                            if (hasDown) {
                                hasDown = false
                                val dist = hypot((x - downX).toDouble(), (y - downY).toDouble())
                                if (dist < 24.0) {
                                    dispatchTap(x, y)
                                } else {
                                    dispatchSwipe(downX, downY, x, y, 220L)
                                }
                            } else {
                                dispatchTap(x, y)
                            }
                        }
                        "click" -> dispatchTap(x, y)
                        "right_click" -> performGlobalAction(GLOBAL_ACTION_BACK)
                        "scroll" -> {
                            val now = System.currentTimeMillis()
                            if (now - lastScrollAtMs < 180L) return
                            lastScrollAtMs = now
                            val dx = obj.optDouble("dx", 0.0).toFloat()
                            val dy = obj.optDouble("dy", 0.0).toFloat()
                            if (kotlin.math.abs(dy) >= kotlin.math.abs(dx)) {
                                val dir = if (dy >= 0f) 1f else -1f
                                val mag = (kotlin.math.abs(dy) * 8f).coerceIn(screenH * 0.25f, screenH * 0.55f)
                                val startY = if (dir > 0f) (screenH * 0.35f) else (screenH * 0.65f)
                                val endY = (startY + dir * mag).coerceIn(screenH * 0.12f, screenH * 0.88f)
                                val sx = x.coerceIn(screenW * 0.15f, screenW * 0.85f)
                                dispatchSwipe(sx, startY, sx, endY, 220L)
                            } else {
                                val dir = if (dx >= 0f) 1f else -1f
                                val mag = (kotlin.math.abs(dx) * 8f).coerceIn(screenW * 0.28f, screenW * 0.65f)
                                val startX = if (dir > 0f) (screenW * 0.25f) else (screenW * 0.75f)
                                val endX = (startX + dir * mag).coerceIn(screenW * 0.10f, screenW * 0.90f)
                                val sy = y.coerceIn(screenH * 0.20f, screenH * 0.80f)
                                dispatchSwipe(startX, sy, endX, sy, 220L)
                            }
                        }
                    }
                }
                "system" -> {
                    when (obj.optString("action")) {
                        "back" -> performGlobalAction(GLOBAL_ACTION_BACK)
                        "home" -> performGlobalAction(GLOBAL_ACTION_HOME)
                        "recents" -> performGlobalAction(GLOBAL_ACTION_RECENTS)
                        "swipe_up" -> dispatchSwipe(screenW * 0.5f, screenH * 0.72f, screenW * 0.5f, screenH * 0.26f, 240L)
                        "swipe_down" -> dispatchSwipe(screenW * 0.5f, screenH * 0.28f, screenW * 0.5f, screenH * 0.74f, 240L)
                        "swipe_left" -> dispatchSwipe(screenW * 0.80f, screenH * 0.5f, screenW * 0.20f, screenH * 0.5f, 220L)
                        "swipe_right" -> dispatchSwipe(screenW * 0.20f, screenH * 0.5f, screenW * 0.80f, screenH * 0.5f, 220L)
                    }
                }
                "key" -> {
                    val action = obj.optString("action")
                    if (action == "text") {
                        injectText(obj.optString("text"))
                    } else {
                        when (obj.optString("key").lowercase()) {
                            "escape" -> performGlobalAction(GLOBAL_ACTION_BACK)
                            "enter" -> injectEnter()
                            "backspace" -> injectBackspace()
                        }
                    }
                }
            }
        } catch (_: Exception) {
            // Ignore malformed input events
        }
    }

    private fun dispatchTap(x: Float, y: Float) {
        val path = Path().apply { moveTo(x, y) }
        val stroke = GestureDescription.StrokeDescription(path, 0L, 45L)
        dispatchGesture(GestureDescription.Builder().addStroke(stroke).build(), null, null)
    }

    private fun dispatchSwipe(x1: Float, y1: Float, x2: Float, y2: Float, durationMs: Long) {
        val path = Path().apply {
            moveTo(x1, y1)
            lineTo(x2, y2)
        }
        val stroke = GestureDescription.StrokeDescription(path, 0L, durationMs)
        dispatchGesture(GestureDescription.Builder().addStroke(stroke).build(), null, null)
    }

    private fun injectText(text: String) {
        if (text.isEmpty()) return
        val focused = rootInActiveWindow?.findFocus(AccessibilityNodeInfo.FOCUS_INPUT) ?: return
        try {
            val existing = focused.text?.toString()
            val isHint = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && focused.isShowingHintText
            val newText = if (existing.isNullOrEmpty() || isHint) text else existing + text
            val args = Bundle().apply {
                putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, newText)
            }
            if (!focused.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args)) {
                val cm = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                cm?.setPrimaryClip(ClipData.newPlainText("LanHubInput", text))
                focused.performAction(AccessibilityNodeInfo.ACTION_PASTE)
            }
        } finally {
            @Suppress("DEPRECATION")
            focused.recycle()
        }
    }

    private fun injectEnter() {
        val focused = rootInActiveWindow?.findFocus(AccessibilityNodeInfo.FOCUS_INPUT) ?: return
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                focused.performAction(AccessibilityNodeInfo.AccessibilityAction.ACTION_IME_ENTER.id)
            }
        } finally {
            @Suppress("DEPRECATION")
            focused.recycle()
        }
    }

    private fun injectBackspace() {
        val focused = rootInActiveWindow?.findFocus(AccessibilityNodeInfo.FOCUS_INPUT) ?: return
        try {
            val existing = focused.text?.toString() ?: return
            if (existing.isEmpty()) return
            val trimmed = existing.dropLast(1)
            val args = Bundle().apply {
                putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, trimmed)
            }
            focused.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args)
        } finally {
            @Suppress("DEPRECATION")
            focused.recycle()
        }
    }
}
