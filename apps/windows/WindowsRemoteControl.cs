using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace LanHubWindows;

internal sealed class WindowsRemoteToastWindow
{
    private Window? _win;

    public void Show(string message)
    {
        Hide();
        var border = new Border
        {
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 24, 24, 27)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 239, 68, 68)),
            BorderThickness = new Thickness(1.2),
            CornerRadius = new CornerRadius(20),
            Padding = new Thickness(18, 9, 18, 9),
            Child = new TextBlock
            {
                Text = $"🔴 {message}",
                Foreground = System.Windows.Media.Brushes.White,
                FontSize = 13,
                FontWeight = FontWeights.SemiBold,
                HorizontalAlignment = System.Windows.HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            }
        };

        var win = new Window
        {
            Content = border,
            WindowStyle = WindowStyle.None,
            AllowsTransparency = true,
            Background = System.Windows.Media.Brushes.Transparent,
            Topmost = true,
            ShowInTaskbar = false,
            ShowActivated = false,
            IsHitTestVisible = false,
            SizeToContent = SizeToContent.WidthAndHeight,
            WindowStartupLocation = WindowStartupLocation.Manual
        };

        win.Loaded += (_, _) =>
        {
            var area = SystemParameters.WorkArea;
            win.Left = area.Left + (area.Width - win.ActualWidth) / 2.0;
            win.Top = area.Top + 16.0;
        };
        win.Show();
        _win = win;
    }

    public void Hide()
    {
        try { _win?.Close(); } catch { }
        _win = null;
    }
}

internal sealed class WindowsInputInjector
{
    private const uint INPUT_MOUSE = 0;
    private const uint INPUT_KEYBOARD = 1;

    private const uint MOUSEEVENTF_MOVE = 0x0001;
    private const uint MOUSEEVENTF_LEFTDOWN = 0x0002;
    private const uint MOUSEEVENTF_LEFTUP = 0x0004;
    private const uint MOUSEEVENTF_RIGHTDOWN = 0x0008;
    private const uint MOUSEEVENTF_RIGHTUP = 0x0010;
    private const uint MOUSEEVENTF_WHEEL = 0x0800;
    private const uint MOUSEEVENTF_HWHEEL = 0x01000;
    private const uint MOUSEEVENTF_VIRTUALDESK = 0x4000;
    private const uint MOUSEEVENTF_ABSOLUTE = 0x8000;

    private const uint KEYEVENTF_KEYUP = 0x0002;
    private const uint KEYEVENTF_UNICODE = 0x0004;

    [StructLayout(LayoutKind.Sequential)]
    private struct INPUT
    {
        public uint type;
        public InputUnion u;
    }

    [StructLayout(LayoutKind.Explicit)]
    private struct InputUnion
    {
        [FieldOffset(0)] public MOUSEINPUT mi;
        [FieldOffset(0)] public KEYBDINPUT ki;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct MOUSEINPUT
    {
        public int dx;
        public int dy;
        public uint mouseData;
        public uint dwFlags;
        public uint time;
        public UIntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct KEYBDINPUT
    {
        public ushort wVk;
        public ushort wScan;
        public uint dwFlags;
        public uint time;
        public UIntPtr dwExtraInfo;
    }

    [DllImport("user32.dll", SetLastError = true)]
    private static extern uint SendInput(uint nInputs, INPUT[] pInputs, int cbSize);

    public void HandleInputJson(string json)
    {
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            string kind = root.TryGetProperty("kind", out var k) ? k.GetString() ?? "" : "";

            if (kind == "pointer")
            {
                string action = root.TryGetProperty("action", out var a) ? a.GetString() ?? "" : "";
                double nx = root.TryGetProperty("nx", out var xEl) ? Math.Clamp(xEl.GetDouble(), 0.0, 1.0) : 0.5;
                double ny = root.TryGetProperty("ny", out var yEl) ? Math.Clamp(yEl.GetDouble(), 0.0, 1.0) : 0.5;
                int absX = (int)Math.Round(nx * 65535.0);
                int absY = (int)Math.Round(ny * 65535.0);

                switch (action)
                {
                    case "down":
                        SendMouse(absX, absY, MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_LEFTDOWN, 0);
                        break;
                    case "move":
                        SendMouse(absX, absY, MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK, 0);
                        break;
                    case "up":
                        SendMouse(absX, absY, MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_LEFTUP, 0);
                        break;
                    case "click":
                        SendMouse(absX, absY, MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_LEFTDOWN, 0);
                        SendMouse(absX, absY, MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_LEFTUP, 0);
                        break;
                    case "right_click":
                        SendMouse(absX, absY, MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_RIGHTDOWN, 0);
                        SendMouse(absX, absY, MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | MOUSEEVENTF_RIGHTUP, 0);
                        break;
                    case "scroll":
                        double dy = root.TryGetProperty("dy", out var dyEl) ? dyEl.GetDouble() : 0.0;
                        double dx = root.TryGetProperty("dx", out var dxEl) ? dxEl.GetDouble() : 0.0;
                        SendMouse(absX, absY, MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK, 0);
                        if (Math.Abs(dy) >= 0.5)
                        {
                            int delta = (int)Math.Clamp(dy * 3.0, -600, 600);
                            if (delta == 0) delta = dy > 0 ? 120 : -120;
                            SendMouse(0, 0, MOUSEEVENTF_WHEEL, unchecked((uint)delta));
                        }
                        if (Math.Abs(dx) >= 0.5)
                        {
                            int deltaX = (int)Math.Clamp(dx * 3.0, -600, 600);
                            if (deltaX != 0) SendMouse(0, 0, MOUSEEVENTF_HWHEEL, unchecked((uint)deltaX));
                        }
                        break;
                }
            }
            else if (kind == "key")
            {
                string action = root.TryGetProperty("action", out var a) ? a.GetString() ?? "" : "";
                if (action == "text")
                {
                    string text = root.TryGetProperty("text", out var t) ? t.GetString() ?? "" : "";
                    if (!string.IsNullOrEmpty(text)) InjectUnicodeText(text);
                }
                else
                {
                    string key = root.TryGetProperty("key", out var ky) ? ky.GetString() ?? "" : "";
                    InjectNamedKey(key);
                }
            }
        }
        catch { }
    }

    private static void SendMouse(int dx, int dy, uint flags, uint mouseData)
    {
        var inputs = new[]
        {
            new INPUT
            {
                type = INPUT_MOUSE,
                u = new InputUnion
                {
                    mi = new MOUSEINPUT { dx = dx, dy = dy, dwFlags = flags, mouseData = mouseData }
                }
            }
        };
        SendInput(1, inputs, Marshal.SizeOf<INPUT>());
    }

    private static void InjectUnicodeText(string text)
    {
        foreach (char ch in text)
        {
            var inputs = new[]
            {
                new INPUT
                {
                    type = INPUT_KEYBOARD,
                    u = new InputUnion { ki = new KEYBDINPUT { wVk = 0, wScan = ch, dwFlags = KEYEVENTF_UNICODE } }
                },
                new INPUT
                {
                    type = INPUT_KEYBOARD,
                    u = new InputUnion { ki = new KEYBDINPUT { wVk = 0, wScan = ch, dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP } }
                }
            };
            SendInput(2, inputs, Marshal.SizeOf<INPUT>());
        }
    }

    private static void InjectNamedKey(string name)
    {
        switch (name.ToLowerInvariant())
        {
            case "enter": SendVk(0x0D); break;
            case "backspace": SendVk(0x08); break;
            case "escape": SendVk(0x1B); break;
            case "tab": SendVk(0x09); break;
            case "space": SendVk(0x20); break;
            case "left": SendVk(0x25); break;
            case "up": SendVk(0x26); break;
            case "right": SendVk(0x27); break;
            case "down": SendVk(0x28); break;
            case "copy": SendCtrlCombo(0x43); break;
            case "paste": SendCtrlCombo(0x56); break;
            case "select_all": SendCtrlCombo(0x41); break;
            case "undo": SendCtrlCombo(0x5A); break;
        }
    }

    private static void SendVk(ushort vk)
    {
        var inputs = new[]
        {
            new INPUT { type = INPUT_KEYBOARD, u = new InputUnion { ki = new KEYBDINPUT { wVk = vk } } },
            new INPUT { type = INPUT_KEYBOARD, u = new InputUnion { ki = new KEYBDINPUT { wVk = vk, dwFlags = KEYEVENTF_KEYUP } } }
        };
        SendInput(2, inputs, Marshal.SizeOf<INPUT>());
    }

    private static void SendCtrlCombo(ushort vk)
    {
        const ushort VK_CONTROL = 0x11;
        var inputs = new[]
        {
            new INPUT { type = INPUT_KEYBOARD, u = new InputUnion { ki = new KEYBDINPUT { wVk = VK_CONTROL } } },
            new INPUT { type = INPUT_KEYBOARD, u = new InputUnion { ki = new KEYBDINPUT { wVk = vk } } },
            new INPUT { type = INPUT_KEYBOARD, u = new InputUnion { ki = new KEYBDINPUT { wVk = vk, dwFlags = KEYEVENTF_KEYUP } } },
            new INPUT { type = INPUT_KEYBOARD, u = new InputUnion { ki = new KEYBDINPUT { wVk = VK_CONTROL, dwFlags = KEYEVENTF_KEYUP } } }
        };
        SendInput(4, inputs, Marshal.SizeOf<INPUT>());
    }
}

internal sealed class WindowsScreenHost
{
    private volatile bool _running;
    private Thread? _thread;

    public void Start(int maxFps, int maxWidth, Action<ushort, ushort, byte[]> onJpegFrame)
    {
        Stop();
        _running = true;
        int fps = Math.Clamp(maxFps, 6, 18);
        int intervalMs = Math.Max(45, 1000 / fps);
        int capMaxW = Math.Clamp(maxWidth, 640, 1280);

        _thread = new Thread(() =>
        {
            var jpegCodec = ImageCodecInfo.GetImageEncoders().FirstOrDefault(c => c.MimeType == "image/jpeg");
            using var encParams = new EncoderParameters(1);
            encParams.Param[0] = new EncoderParameter(System.Drawing.Imaging.Encoder.Quality, 68L);

            while (_running)
            {
                var t0 = Environment.TickCount64;
                try
                {
                    var bounds = System.Windows.Forms.SystemInformation.VirtualScreen;
                    int srcW = Math.Max(320, bounds.Width);
                    int srcH = Math.Max(240, bounds.Height);
                    double scale = srcW > capMaxW ? (double)capMaxW / srcW : 1.0;
                    int dstW = Math.Max(320, ((int)(srcW * scale)) & ~1);
                    int dstH = Math.Max(240, ((int)(srcH * scale)) & ~1);

                    using var fullBmp = new Bitmap(srcW, srcH, System.Drawing.Imaging.PixelFormat.Format24bppRgb);
                    using (var g = Graphics.FromImage(fullBmp))
                    {
                        g.CopyFromScreen(bounds.Left, bounds.Top, 0, 0, new System.Drawing.Size(srcW, srcH), CopyPixelOperation.SourceCopy);
                    }

                    using var scaledBmp = new Bitmap(dstW, dstH, System.Drawing.Imaging.PixelFormat.Format24bppRgb);
                    using (var g2 = Graphics.FromImage(scaledBmp))
                    {
                        g2.InterpolationMode = InterpolationMode.Bilinear;
                        g2.DrawImage(fullBmp, 0, 0, dstW, dstH);
                    }

                    using var ms = new MemoryStream(65536);
                    if (jpegCodec != null)
                    {
                        scaledBmp.Save(ms, jpegCodec, encParams);
                    }
                    else
                    {
                        scaledBmp.Save(ms, ImageFormat.Jpeg);
                    }
                    var bytes = ms.ToArray();
                    if (bytes.Length > 0 && _running)
                    {
                        onJpegFrame((ushort)dstW, (ushort)dstH, bytes);
                    }
                }
                catch
                {
                    Thread.Sleep(250);
                }

                long elapsed = Environment.TickCount64 - t0;
                int sleepMs = intervalMs - (int)elapsed;
                if (sleepMs > 0) Thread.Sleep(sleepMs);
            }
        })
        {
            IsBackground = true,
            Name = "LanHubWinScreenHost"
        };
        _thread.Start();
    }

    public void Stop()
    {
        _running = false;
        try { _thread?.Join(400); } catch { }
        _thread = null;
    }
}

internal sealed class WindowsRemoteViewerWindow : Window
{
    private readonly string _peerOs;
    private readonly Action<string, double, double, double, double> _onPointer;
    private readonly Action<string> _onKey;
    private readonly Action<string> _onText;
    private readonly Action<string> _onSystem;
    private readonly System.Windows.Controls.Image _videoImage;
    private readonly TextBlock _waitingText;
    private readonly System.Windows.Controls.TextBox _textInput;
    private bool _isPointerDown;

    public string PeerId { get; }

    public WindowsRemoteViewerWindow(
        string peerId,
        string peerName,
        string peerOs,
        Action<string, double, double, double, double> onPointer,
        Action<string> onKey,
        Action<string> onText,
        Action<string> onSystem,
        Action onDisconnect
    )
    {
        PeerId = peerId;
        _peerOs = peerOs;
        _onPointer = onPointer;
        _onKey = onKey;
        _onText = onText;
        _onSystem = onSystem;

        Title = $"远程控制：{peerName} ({peerOs.ToUpperInvariant()})";
        Width = 960;
        Height = 660;
        MinWidth = 720;
        MinHeight = 480;
        Background = System.Windows.Media.Brushes.Black;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;

        var root = new DockPanel();

        // Top toolbar
        var topBar = new DockPanel
        {
            Background = new SolidColorBrush(System.Windows.Media.Color.FromRgb(17, 24, 39)),
            Margin = new Thickness(0)
        };
        var titleText = new TextBlock
        {
            Text = $"🟢 远程控制：{peerName} ({peerOs.ToUpperInvariant()})",
            Foreground = System.Windows.Media.Brushes.White,
            FontWeight = FontWeights.SemiBold,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(12, 8, 12, 8)
        };
        var rightBtns = new StackPanel
        {
            Orientation = System.Windows.Controls.Orientation.Horizontal,
            Margin = new Thickness(8, 6, 10, 6)
        };
        if (peerOs.Equals("android", StringComparison.OrdinalIgnoreCase))
        {
            rightBtns.Children.Add(MakeBarBtn("↓下滑", () => _onSystem("swipe_up")));
            rightBtns.Children.Add(MakeBarBtn("↑上滑", () => _onSystem("swipe_down")));
            rightBtns.Children.Add(MakeBarBtn("返回", () => _onSystem("back")));
            rightBtns.Children.Add(MakeBarBtn("Home", () => _onSystem("home")));
            rightBtns.Children.Add(MakeBarBtn("多任务", () => _onSystem("recents")));
        }
        else
        {
            rightBtns.Children.Add(MakeBarBtn("Esc", () => _onKey("escape")));
            rightBtns.Children.Add(MakeBarBtn("复制", () => _onKey("copy")));
            rightBtns.Children.Add(MakeBarBtn("粘贴", () => _onKey("paste")));
        }
        var closeBtn = MakeBarBtn("断开控制", () => Close());
        closeBtn.Background = new SolidColorBrush(System.Windows.Media.Color.FromRgb(220, 38, 38));
        closeBtn.Foreground = System.Windows.Media.Brushes.White;
        rightBtns.Children.Add(closeBtn);

        DockPanel.SetDock(rightBtns, Dock.Right);
        topBar.Children.Add(rightBtns);
        topBar.Children.Add(titleText);
        DockPanel.SetDock(topBar, Dock.Top);
        root.Children.Add(topBar);

        // Bottom UTF-8 text input bar
        var bottomBar = new DockPanel
        {
            Background = new SolidColorBrush(System.Windows.Media.Color.FromRgb(31, 41, 55))
        };
        var bottomBtns = new StackPanel
        {
            Orientation = System.Windows.Controls.Orientation.Horizontal,
            Margin = new Thickness(6)
        };
        _textInput = new System.Windows.Controls.TextBox
        {
            Margin = new Thickness(8, 6, 4, 6),
            Padding = new Thickness(6, 4, 6, 4),
            VerticalContentAlignment = VerticalAlignment.Center
        };
        _textInput.KeyDown += (_, e) =>
        {
            if (e.Key == Key.Enter)
            {
                SendInputText();
                e.Handled = true;
            }
        };
        bottomBtns.Children.Add(MakeBarBtn("发送文本", SendInputText));
        bottomBtns.Children.Add(MakeBarBtn("回车", () => _onKey("enter")));
        bottomBtns.Children.Add(MakeBarBtn("退格", () => _onKey("backspace")));

        DockPanel.SetDock(bottomBtns, Dock.Right);
        bottomBar.Children.Add(bottomBtns);
        bottomBar.Children.Add(_textInput);
        DockPanel.SetDock(bottomBar, Dock.Bottom);
        root.Children.Add(bottomBar);

        // Center video canvas
        var canvasGrid = new Grid { Background = System.Windows.Media.Brushes.Black, Focusable = true };
        _videoImage = new System.Windows.Controls.Image
        {
            Stretch = Stretch.Uniform,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };
        _waitingText = new TextBlock
        {
            Text = $"正在等待 {peerName} 推送画面...",
            Foreground = System.Windows.Media.Brushes.LightGray,
            FontSize = 14,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center
        };
        canvasGrid.Children.Add(_videoImage);
        canvasGrid.Children.Add(_waitingText);

        canvasGrid.MouseLeftButtonDown += (_, e) =>
        {
            canvasGrid.Focus();
            if (TryGetNormalized(e.GetPosition(_videoImage), false, out double nx, out double ny))
            {
                _isPointerDown = true;
                canvasGrid.CaptureMouse();
                _onPointer("down", nx, ny, 0, 0);
            }
        };
        canvasGrid.MouseMove += (_, e) =>
        {
            if (!_isPointerDown) return;
            if (TryGetNormalized(e.GetPosition(_videoImage), true, out double nx, out double ny))
            {
                _onPointer("move", nx, ny, 0, 0);
            }
        };
        canvasGrid.MouseLeftButtonUp += (_, e) =>
        {
            if (!_isPointerDown) return;
            _isPointerDown = false;
            canvasGrid.ReleaseMouseCapture();
            if (TryGetNormalized(e.GetPosition(_videoImage), true, out double nx, out double ny))
            {
                _onPointer("up", nx, ny, 0, 0);
            }
        };
        canvasGrid.MouseRightButtonDown += (_, e) =>
        {
            if (TryGetNormalized(e.GetPosition(_videoImage), false, out double nx, out double ny))
            {
                _onPointer("right_click", nx, ny, 0, 0);
            }
        };
        canvasGrid.MouseWheel += (_, e) =>
        {
            if (TryGetNormalized(e.GetPosition(_videoImage), false, out double nx, out double ny))
            {
                _onPointer("scroll", nx, ny, 0, e.Delta);
            }
        };
        canvasGrid.KeyDown += (_, e) =>
        {
            if (_textInput.IsKeyboardFocusWithin) return;
            if (_peerOs.Equals("android", StringComparison.OrdinalIgnoreCase))
            {
                switch (e.Key)
                {
                    case Key.Down: _onSystem("swipe_up"); e.Handled = true; return;
                    case Key.Up: _onSystem("swipe_down"); e.Handled = true; return;
                    case Key.Left: _onSystem("swipe_right"); e.Handled = true; return;
                    case Key.Right: _onSystem("swipe_left"); e.Handled = true; return;
                }
            }
            switch (e.Key)
            {
                case Key.Enter: _onKey("enter"); e.Handled = true; break;
                case Key.Back: _onKey("backspace"); e.Handled = true; break;
                case Key.Escape: _onKey("escape"); e.Handled = true; break;
                case Key.Tab: _onKey("tab"); e.Handled = true; break;
                case Key.Left: _onKey("left"); e.Handled = true; break;
                case Key.Right: _onKey("right"); e.Handled = true; break;
                case Key.Up: _onKey("up"); e.Handled = true; break;
                case Key.Down: _onKey("down"); e.Handled = true; break;
            }
        };

        root.Children.Add(canvasGrid);
        Content = root;

        Closed += (_, _) => onDisconnect();
    }

    public void UpdateJpegFrame(byte[] jpegBytes)
    {
        try
        {
            using var ms = new MemoryStream(jpegBytes);
            var bmp = new BitmapImage();
            bmp.BeginInit();
            bmp.CacheOption = BitmapCacheOption.OnLoad;
            bmp.StreamSource = ms;
            bmp.EndInit();
            bmp.Freeze();

            Dispatcher.BeginInvoke(() =>
            {
                _videoImage.Source = bmp;
                _waitingText.Visibility = Visibility.Collapsed;
            });
        }
        catch { }
    }

    private bool TryGetNormalized(System.Windows.Point pt, bool clampOutside, out double nx, out double ny)
    {
        nx = 0.5;
        ny = 0.5;
        double w = _videoImage.ActualWidth;
        double h = _videoImage.ActualHeight;
        if (w <= 1 || h <= 1) return false;
        if (!clampOutside && (pt.X < 0 || pt.Y < 0 || pt.X > w || pt.Y > h)) return false;
        nx = Math.Clamp(pt.X / w, 0.0, 1.0);
        ny = Math.Clamp(pt.Y / h, 0.0, 1.0);
        return true;
    }

    private void SendInputText()
    {
        string text = _textInput.Text;
        if (string.IsNullOrEmpty(text)) return;
        _onText(text);
        _textInput.Text = "";
    }

    private static System.Windows.Controls.Button MakeBarBtn(string label, Action onClick)
    {
        var b = new System.Windows.Controls.Button
        {
            Content = label,
            Padding = new Thickness(10, 4, 10, 4),
            Margin = new Thickness(4, 0, 0, 0)
        };
        b.Click += (_, _) => onClick();
        return b;
    }
}
