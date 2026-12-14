package com.lanhub.app

import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView

@Composable
fun RemoteViewerOverlay(
    peer: PeerDevice,
    videoWidth: Int,
    videoHeight: Int,
    decoder: AndroidH264SurfaceDecoder,
    onRequestKeyframe: () -> Unit,
    onPointer: (action: String, nx: Double, ny: Double, dx: Double, dy: Double) -> Unit,
    onSendKey: (String) -> Unit,
    onSendText: (String) -> Unit,
    onSendSystem: (String) -> Unit,
    onClose: () -> Unit
) {
    var rightClickMode by remember { mutableStateOf(false) }
    var showKeyboardBar by remember { mutableStateOf(false) }
    var textInput by remember { mutableStateOf("") }

    val currentRightClick by rememberUpdatedState(rightClickMode)
    val currentOnPointer by rememberUpdatedState(onPointer)
    val currentOnRequestKeyframe by rememberUpdatedState(onRequestKeyframe)

    DisposableEffect(Unit) {
        onDispose {
            decoder.detachSurface()
        }
    }

    Surface(
        modifier = Modifier.fillMaxSize(),
        color = Color.Black
    ) {
        Column(modifier = Modifier.fillMaxSize()) {
            // Top Compact Control Bar
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .background(Color(0xFF111827))
                    .padding(horizontal = 10.dp, vertical = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = "远控: ${peer.deviceName}",
                    color = Color.White,
                    style = MaterialTheme.typography.titleSmall
                )
                Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                    TextButton(
                        onClick = { rightClickMode = !rightClickMode },
                        contentPadding = PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                    ) {
                        Text(
                            if (rightClickMode) "右键:开" else "左键",
                            color = if (rightClickMode) Color(0xFFFBBF24) else Color.White,
                            style = MaterialTheme.typography.labelMedium
                        )
                    }
                    TextButton(
                        onClick = { showKeyboardBar = !showKeyboardBar },
                        contentPadding = PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                    ) {
                        Text("键盘", color = Color.White, style = MaterialTheme.typography.labelMedium)
                    }
                    TextButton(
                        onClick = onClose,
                        contentPadding = PaddingValues(horizontal = 8.dp, vertical = 2.dp)
                    ) {
                        Text("断开", color = Color(0xFFF87171), style = MaterialTheme.typography.labelMedium)
                    }
                }
            }

            // Remote H.264 Video Canvas (Aspect-Fit + Accurate Normalized Touch Mapping)
            BoxWithConstraints(
                modifier = Modifier
                    .weight(1f)
                    .fillMaxWidth()
                    .background(Color.Black),
                contentAlignment = Alignment.Center
            ) {
                val ratio = if (videoWidth > 0 && videoHeight > 0) {
                    (videoWidth.toFloat() / videoHeight.toFloat()).coerceIn(0.35f, 3.0f)
                } else {
                    16f / 10f
                }
                val boxRatio = if (maxHeight.value > 0f) maxWidth.value / maxHeight.value else 1f
                val targetW = if (ratio > boxRatio) maxWidth else maxHeight * ratio
                val targetH = if (ratio > boxRatio) maxWidth / ratio else maxHeight

                AndroidView(
                    factory = { ctx ->
                        SurfaceView(ctx).apply {
                            holder.addCallback(object : SurfaceHolder.Callback {
                                override fun surfaceCreated(holder: SurfaceHolder) {
                                    decoder.attachSurface(holder.surface)
                                    currentOnRequestKeyframe()
                                }

                                override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
                                    decoder.attachSurface(holder.surface)
                                }

                                override fun surfaceDestroyed(holder: SurfaceHolder) {
                                    decoder.detachSurface()
                                }
                            })
                            setOnTouchListener { v, event ->
                                val w = v.width.toDouble().coerceAtLeast(1.0)
                                val h = v.height.toDouble().coerceAtLeast(1.0)
                                val nx = (event.x.toDouble() / w).coerceIn(0.0, 1.0)
                                val ny = (event.y.toDouble() / h).coerceIn(0.0, 1.0)
                                val isRight = currentRightClick
                                when (event.actionMasked) {
                                    MotionEvent.ACTION_DOWN -> {
                                        if (isRight) {
                                            currentOnPointer("right_click", nx, ny, 0.0, 0.0)
                                        } else {
                                            currentOnPointer("down", nx, ny, 0.0, 0.0)
                                        }
                                        true
                                    }
                                    MotionEvent.ACTION_MOVE -> {
                                        if (!isRight) {
                                            currentOnPointer("move", nx, ny, 0.0, 0.0)
                                        }
                                        true
                                    }
                                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                                        if (!isRight) {
                                            currentOnPointer("up", nx, ny, 0.0, 0.0)
                                        }
                                        true
                                    }
                                    else -> false
                                }
                            }
                        }
                    },
                    modifier = Modifier
                        .width(targetW)
                        .height(targetH)
                )

                if (videoWidth == 0 || videoHeight == 0) {
                    Text(
                        text = "正在等待 ${peer.deviceName} 推送画面...",
                        color = Color.White.copy(alpha = 0.8f),
                        style = MaterialTheme.typography.bodyMedium
                    )
                }
            }

            // Optional Keyboard & Quick Keys Bar
            if (showKeyboardBar) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .background(Color(0xFF1F2937))
                        .padding(10.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        OutlinedTextField(
                            value = textInput,
                            onValueChange = { textInput = it },
                            placeholder = { Text("输入中文或英文发送...", color = Color.LightGray) },
                            singleLine = true,
                            colors = OutlinedTextFieldDefaults.colors(
                                focusedTextColor = Color.White,
                                unfocusedTextColor = Color.White,
                                focusedBorderColor = Color(0xFF60A5FA),
                                unfocusedBorderColor = Color(0xFF6B7280),
                                cursorColor = Color.White
                            ),
                            modifier = Modifier.weight(1f)
                        )
                        Spacer(modifier = Modifier.width(8.dp))
                        Button(
                            onClick = {
                                if (textInput.isNotEmpty()) {
                                    onSendText(textInput)
                                    textInput = ""
                                }
                            }
                        ) {
                            Text("发送")
                        }
                    }

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceEvenly
                    ) {
                        OutlinedButton(onClick = { onSendKey("enter") }, contentPadding = PaddingValues(horizontal = 8.dp)) {
                            Text("回车", color = Color.White)
                        }
                        OutlinedButton(onClick = { onSendKey("backspace") }, contentPadding = PaddingValues(horizontal = 8.dp)) {
                            Text("退格", color = Color.White)
                        }
                        OutlinedButton(onClick = { onSendKey("escape") }, contentPadding = PaddingValues(horizontal = 8.dp)) {
                            Text("Esc", color = Color.White)
                        }
                        OutlinedButton(onClick = { onPointer("scroll", 0.5, 0.5, 0.0, 120.0) }, contentPadding = PaddingValues(horizontal = 8.dp)) {
                            Text("上滚", color = Color.White)
                        }
                        OutlinedButton(onClick = { onPointer("scroll", 0.5, 0.5, 0.0, -120.0) }, contentPadding = PaddingValues(horizontal = 8.dp)) {
                            Text("下滚", color = Color.White)
                        }
                    }

                    if (peer.os.equals("android", ignoreCase = true)) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceEvenly
                        ) {
                            OutlinedButton(onClick = { onSendSystem("back") }) { Text("返回", color = Color.White) }
                            OutlinedButton(onClick = { onSendSystem("home") }) { Text("Home", color = Color.White) }
                            OutlinedButton(onClick = { onSendSystem("recents") }) { Text("多任务", color = Color.White) }
                        }
                    }
                }
            }
        }
    }
}
