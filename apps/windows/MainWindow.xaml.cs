using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Microsoft.Win32;

namespace LanHubWindows;

public sealed class PeerRow
{
    public string DeviceId { get; set; } = "";
    public string DeviceName { get; set; } = "";
    public string Os { get; set; } = "";
    public string StatusBadge { get; set; } = "";
    public string EndpointLine { get; set; } = "";
    public string MetricsLine { get; set; } = "";
    public bool Paired { get; set; }
    public bool Connected { get; set; }
    public Visibility PairButtonVisibility => Paired ? Visibility.Collapsed : Visibility.Visible;
    public Visibility PairedActionsVisibility => Paired ? Visibility.Visible : Visibility.Collapsed;
}

public sealed class NotificationRow
{
    public string Header { get; set; } = "";
    public string Title { get; set; } = "";
    public string Body { get; set; } = "";
}

public sealed class ClipboardRow
{
    public string Kind { get; set; } = "text";
    public string Header { get; set; } = "";
    public string Preview { get; set; } = "";
    public string Text { get; set; } = "";
    public string FilePath { get; set; } = "";
}

public sealed class TransferRow
{
    public string TransferId { get; set; } = "";
    public string TitleLine { get; set; } = "";
    public int Progress { get; set; }
    public string StatusLine { get; set; } = "";
    public string SavedPath { get; set; } = "";
}

public partial class MainWindow : Window
{
    private IntPtr _handle = IntPtr.Zero;
    private LanHubNative.LanhubEventCallback? _callbackPin;
    private LanHubNative.LanhubVideoCallback? _videoCallbackPin;
    private readonly WindowsMetricsCollector _metrics = new();
    private readonly WindowsRemoteToastWindow _remoteToast = new();
    private readonly WindowsInputInjector _inputInjector = new();
    private readonly WindowsScreenHost _screenHost = new();
    private string? _activeHostPeerId;
    private WindowsRemoteViewerWindow? _viewerWindow;
    private readonly DispatcherTimer _metricsTimer = new();
    private readonly DispatcherTimer _clipTimer = new();
    private readonly StringBuilder _logBuilder = new();

    private readonly ObservableCollection<PeerRow> _peers = new();
    private readonly ObservableCollection<NotificationRow> _notifications = new();
    private readonly ObservableCollection<ClipboardRow> _clipboard = new();
    private readonly ObservableCollection<TransferRow> _transfers = new();

    private string _lastLocalClipText = "";
    private Window? _activePinDisplayDialog;
    private Window? _activePinInputDialog;
    private System.Windows.Controls.TextBlock? _pinInputErrorLabel;

    public MainWindow()
    {
        InitializeComponent();
        PeersList.ItemsSource = _peers;
        NotificationsList.ItemsSource = _notifications;
        ClipboardList.ItemsSource = _clipboard;
        TransfersList.ItemsSource = _transfers;

        Loaded += (_, _) => InitializeEngine();
        Closed += (_, _) => ShutdownEngine();
    }

    private void InitializeEngine()
    {
        string machineName = Environment.MachineName;
        string dataDir = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
            "LanHub"
        );
        Directory.CreateDirectory(dataDir);

        IntPtr namePtr = Marshal.StringToCoTaskMemUTF8(machineName);
        IntPtr dirPtr = Marshal.StringToCoTaskMemUTF8(dataDir);
        try
        {
            var cfg = new LanHubNative.LanhubConfig
            {
                device_id = IntPtr.Zero,
                device_name = namePtr,
                os_type = LanHubNative.OS_WINDOWS,
                data_dir = dirPtr,
                service_port = 53317,
                discovery_port = 53318
            };
            _handle = LanHubNative.lanhub_create(ref cfg);
        }
        finally
        {
            Marshal.FreeCoTaskMem(namePtr);
            Marshal.FreeCoTaskMem(dirPtr);
        }

        if (_handle == IntPtr.Zero)
        {
            AppendLog("ERROR", "Failed to initialize lanhub_core.dll");
            return;
        }

        string devId = Marshal.PtrToStringUTF8(LanHubNative.lanhub_get_device_id(_handle)) ?? "";
        string fp = Marshal.PtrToStringUTF8(LanHubNative.lanhub_get_fingerprint_short(_handle)) ?? "";
        LocalDeviceTitle.Text = $"{machineName}  (ID: {(devId.Length >= 8 ? devId[..8] : devId)} · FP: {fp})";

        _callbackPin = OnCoreEvent;
        _videoCallbackPin = OnCoreVideo;
        LanHubNative.lanhub_set_event_callback(_handle, _callbackPin, IntPtr.Zero);
        LanHubNative.lanhub_set_video_callback(_handle, _videoCallbackPin, IntPtr.Zero);
        RefreshRelayButtonFromCore();
        LanHubNative.lanhub_start(_handle);

        _metricsTimer.Interval = TimeSpan.FromSeconds(2);
        _metricsTimer.Tick += (_, _) => SampleMetrics();
        _metricsTimer.Start();
        SampleMetrics();

        _clipTimer.Interval = TimeSpan.FromSeconds(1);
        _clipTimer.Tick += (_, _) => PollClipboard();
        _clipTimer.Start();
    }

    private void ShutdownEngine()
    {
        StopHostingScreen();
        try { _viewerWindow?.Close(); } catch { }
        _viewerWindow = null;
        _metricsTimer.Stop();
        _clipTimer.Stop();
        if (_handle != IntPtr.Zero)
        {
            LanHubNative.lanhub_set_video_callback(_handle, null, IntPtr.Zero);
            LanHubNative.lanhub_set_event_callback(_handle, null, IntPtr.Zero);
            LanHubNative.lanhub_stop(_handle);
            LanHubNative.lanhub_destroy(_handle);
            _handle = IntPtr.Zero;
        }
    }

    private void SampleMetrics()
    {
        if (_handle == IntPtr.Zero) return;
        var m = _metrics.Sample();
        string bat = m.BatteryPct >= 0 ? $"{m.BatteryPct}%{(m.IsCharging ? " ⚡" : "")}" : "桌面电源";
        LocalStatusText.Text = $"电量: {bat}  |  ↓{WindowsMetricsCollector.FormatBps(m.NetRxBps)}  ↑{WindowsMetricsCollector.FormatBps(m.NetTxBps)}";

        var st = new LanHubNative.LanhubLocalStatus
        {
            battery_pct = m.BatteryPct,
            is_charging = m.IsCharging ? 1 : 0,
            net_rx_bps = m.NetRxBps,
            net_tx_bps = m.NetTxBps,
            unread_notifications = -1
        };
        LanHubNative.lanhub_update_local_status(_handle, ref st);
    }

    private void PollClipboard()
    {
        if (_handle == IntPtr.Zero || AutoSyncClipCheck.IsChecked != true) return;
        if (!_peers.Any(p => p.Paired && p.Connected)) return;
        try
        {
            if (System.Windows.Clipboard.ContainsText())
            {
                string text = System.Windows.Clipboard.GetText();
                if (!string.IsNullOrEmpty(text) && text != _lastLocalClipText)
                {
                    _lastLocalClipText = text;
                    SendClipboardTextInternal(text);
                }
            }
        }
        catch { }
    }

    private void SendClipboardTextInternal(string text)
    {
        if (_handle == IntPtr.Zero || string.IsNullOrEmpty(text)) return;
        int rc = LanHubNative.CallWithUtf8(text, ptr => LanHubNative.lanhub_send_clipboard_text(_handle, ptr));
        if (rc == 0)
        {
            _clipboard.Insert(0, new ClipboardRow
            {
                Kind = "text",
                Header = $"本机 · {DateTime.Now:HH:mm:ss} · 文本",
                Preview = text.Length > 200 ? text[..200] + "..." : text,
                Text = text
            });
        }
    }

    private void OnCoreEvent(int eventType, IntPtr jsonPayload, IntPtr userData)
    {
        string json = Marshal.PtrToStringUTF8(jsonPayload) ?? "{}";
        Dispatcher.BeginInvoke(() => HandleEventUi(eventType, json));
    }

    private void HandleEventUi(int eventType, string json)
    {
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            switch (eventType)
            {
                case LanHubNative.EVENT_PEERS_CHANGED:
                    UpdatePeers(root);
                    break;
                case LanHubNative.EVENT_LOG:
                    AppendLog(
                        root.TryGetProperty("level", out var lv) ? lv.GetString()?.ToUpperInvariant() ?? "INFO" : "INFO",
                        root.TryGetProperty("message", out var mg) ? mg.GetString() ?? "" : ""
                    );
                    break;
                case LanHubNative.EVENT_PAIR_PIN_DISPLAY:
                    ShowPinDisplayDialog(
                        root.GetProperty("peer_name").GetString() ?? "设备",
                        root.GetProperty("session_id").GetString() ?? "",
                        root.GetProperty("pin").GetString() ?? ""
                    );
                    break;
                case LanHubNative.EVENT_PAIR_INPUT_REQUIRED:
                    ShowPinInputDialog(
                        root.GetProperty("peer_name").GetString() ?? "设备",
                        root.GetProperty("session_id").GetString() ?? ""
                    );
                    break;
                case LanHubNative.EVENT_PAIR_RESULT:
                    bool ok = root.TryGetProperty("success", out var s) && s.GetBoolean();
                    bool fatal = !root.TryGetProperty("fatal", out var f) || f.GetBoolean();
                    string err = root.TryGetProperty("error", out var e) ? e.GetString() ?? "" : "";
                    string pname = root.TryGetProperty("peer_name", out var pn) ? pn.GetString() ?? "" : "";
                    if (ok)
                    {
                        ClosePairingDialogs();
                        ShowBanner($"已与 {pname} 配对成功！");
                    }
                    else
                    {
                        if (_pinInputErrorLabel != null) _pinInputErrorLabel.Text = err;
                        if (fatal)
                        {
                            ClosePairingDialogs();
                            ShowBanner($"配对失败：{err}");
                        }
                    }
                    break;
                case LanHubNative.EVENT_CLIPBOARD_RECEIVED:
                    HandleClipboardReceived(root);
                    break;
                case LanHubNative.EVENT_TRANSFER_PROGRESS:
                    HandleTransferProgress(root);
                    break;
                case LanHubNative.EVENT_NOTIFICATIONS_RECEIVED:
                    HandleNotificationsReceived(root);
                    break;
                case LanHubNative.EVENT_REMOTE_SESSION:
                    HandleRemoteSessionEvent(root);
                    break;
                case LanHubNative.EVENT_REMOTE_INPUT:
                    if (AllowUnattendedRemoteCheck.IsChecked == true && !string.IsNullOrEmpty(_activeHostPeerId))
                    {
                        _inputInjector.HandleInputJson(json);
                    }
                    break;
                case LanHubNative.EVENT_RELAY_STATUS:
                    UpdateRelayButtonFromJson(json);
                    break;
            }
        }
        catch (Exception ex)
        {
            AppendLog("ERROR", $"Event {eventType} error: {ex.Message}");
        }
    }

    private void UpdatePeers(JsonElement root)
    {
        _peers.Clear();
        if (!root.TryGetProperty("peers", out var arr)) return;
        foreach (var p in arr.EnumerateArray())
        {
            bool paired = p.GetProperty("paired").GetBoolean();
            bool connected = p.TryGetProperty("connected", out var c) && c.GetBoolean();
            bool viaRelay = p.TryGetProperty("via_relay", out var vr) && vr.GetBoolean();
            int bat = p.GetProperty("battery_pct").GetInt32();
            bool chg = p.GetProperty("is_charging").GetBoolean();
            ulong rx = p.GetProperty("net_rx_bps").GetUInt64();
            ulong tx = p.GetProperty("net_tx_bps").GetUInt64();
            int notif = p.GetProperty("unread_notifications").GetInt32();

            string batStr = bat >= 0 ? $"{bat}%{(chg ? " ⚡" : "")}" : "--";
            string notifStr = notif >= 0 ? $"{notif} 条" : "--";
            string endpoint = viaRelay ? "服务器中继" : $"{p.GetProperty("ip").GetString()}:{p.GetProperty("port").GetInt32()}";

            _peers.Add(new PeerRow
            {
                DeviceId = p.GetProperty("device_id").GetString() ?? "",
                DeviceName = p.GetProperty("device_name").GetString() ?? "Unknown",
                Os = p.GetProperty("os").GetString() ?? "",
                Paired = paired,
                Connected = connected,
                StatusBadge = paired && connected ? "已加密连接" : (paired ? "已配对 · 重连中" : "未配对"),
                EndpointLine = $"{p.GetProperty("os").GetString()?.ToUpperInvariant()} · {endpoint} · FP {p.GetProperty("fp_short").GetString()}",
                MetricsLine = $"电量: {batStr}  |  ↓{WindowsMetricsCollector.FormatBps(rx)} ↑{WindowsMetricsCollector.FormatBps(tx)}  |  消息: {notifStr}"
            });
        }
    }

    private void HandleClipboardReceived(JsonElement root)
    {
        string kind = root.GetProperty("kind").GetString() ?? "text";
        string src = root.GetProperty("source_device_name").GetString() ?? "对端";
        string text = root.TryGetProperty("text", out var t) ? t.GetString() ?? "" : "";
        string path = root.TryGetProperty("file_path", out var fp) ? fp.GetString() ?? "" : "";

        var row = new ClipboardRow
        {
            Kind = kind,
            Header = $"{src} · {DateTime.Now:HH:mm:ss} · {(kind == "image" ? "图片" : "文本")}",
            Preview = kind == "image" ? $"[剪贴板图片] {path}" : text,
            Text = text,
            FilePath = path
        };
        _clipboard.Insert(0, row);

        if (AutoApplyClipCheck.IsChecked == true)
        {
            ApplyClipboardRow(row);
        }
    }

    private void ApplyClipboardRow(ClipboardRow row)
    {
        try
        {
            if (row.Kind == "text")
            {
                _lastLocalClipText = row.Text;
                System.Windows.Clipboard.SetText(row.Text);
                ShowBanner("已写入 Windows 剪贴板");
            }
            else if (row.Kind == "image" && File.Exists(row.FilePath))
            {
                var bmp = new BitmapImage(new Uri(row.FilePath));
                System.Windows.Clipboard.SetImage(bmp);
                ShowBanner("已将图片写入 Windows 剪贴板");
            }
        }
        catch (Exception ex)
        {
            AppendLog("ERROR", $"Clipboard write error: {ex.Message}");
        }
    }

    private void HandleTransferProgress(JsonElement root)
    {
        string tid = root.GetProperty("transfer_id").GetString() ?? "";
        string dir = root.GetProperty("direction").GetString() ?? "recv";
        string peer = root.GetProperty("peer_name").GetString() ?? "对端";
        string fname = root.GetProperty("file_name").GetString() ?? "";
        int pct = root.GetProperty("progress").GetInt32();
        bool done = root.GetProperty("done").GetBoolean();
        bool ok = root.GetProperty("ok").GetBoolean();
        ulong total = root.GetProperty("total_bytes").GetUInt64();
        string saved = root.GetProperty("saved_path").GetString() ?? "";
        string err = root.GetProperty("error").GetString() ?? "";

        string status = !done ? $"传输中 {pct}%" : (ok ? $"已完成 · {total / 1024} KB" : $"失败：{err}");
        var row = new TransferRow
        {
            TransferId = tid,
            TitleLine = $"{fname}  ({(dir == "send" ? "→" : "←")} {peer})",
            Progress = pct,
            StatusLine = status,
            SavedPath = saved
        };

        int idx = -1;
        for (int i = 0; i < _transfers.Count; i++)
        {
            if (_transfers[i].TransferId == tid) { idx = i; break; }
        }
        if (idx >= 0) _transfers[idx] = row;
        else _transfers.Insert(0, row);

        if (done && ok && dir == "recv")
        {
            ShowBanner($"已收到来自 {peer} 的图片：{fname}");
        }
    }

    private void HandleNotificationsReceived(JsonElement root)
    {
        string peerName = root.GetProperty("peer_name").GetString() ?? "手机";
        string itemsJson = root.GetProperty("items_json").GetString() ?? "[]";
        _notifications.Clear();
        try
        {
            using var arrDoc = JsonDocument.Parse(itemsJson);
            foreach (var item in arrDoc.RootElement.EnumerateArray())
            {
                string app = item.TryGetProperty("app", out var a) ? a.GetString() ?? "" : "";
                string time = item.TryGetProperty("time", out var tm) ? tm.GetString() ?? "" : "";
                _notifications.Add(new NotificationRow
                {
                    Header = $"{peerName} · {app} · {time}",
                    Title = item.TryGetProperty("title", out var tt) ? tt.GetString() ?? "" : "",
                    Body = item.TryGetProperty("text", out var bd) ? bd.GetString() ?? "" : ""
                });
            }
        }
        catch { }
    }

    private void ShowPinDisplayDialog(string peerName, string sessionId, string pin)
    {
        ClosePairingDialogs();
        string formatted = pin.Length == 6 ? $"{pin[..3]} {pin[3..]}" : pin;
        var panel = new StackPanel { Margin = new Thickness(20) };
        panel.Children.Add(new TextBlock { Text = $"「{peerName}」请求配对，请在对端输入 6 位配对码：", TextWrapping = TextWrapping.Wrap });
        panel.Children.Add(new TextBlock
        {
            Text = formatted,
            FontSize = 36,
            FontWeight = FontWeights.Bold,
            FontFamily = new System.Windows.Media.FontFamily("Consolas"),
            HorizontalAlignment = System.Windows.HorizontalAlignment.Center,
            Margin = new Thickness(0, 14, 0, 14)
        });
        var cancelBtn = new System.Windows.Controls.Button { Content = "取消配对", Padding = new Thickness(14, 6, 14, 6), HorizontalAlignment = System.Windows.HorizontalAlignment.Right };
        cancelBtn.Click += (_, _) =>
        {
            LanHubNative.CallWithUtf8(sessionId, ptr => LanHubNative.lanhub_cancel_pair(_handle, ptr));
            ClosePairingDialogs();
        };
        panel.Children.Add(cancelBtn);

        _activePinDisplayDialog = new Window
        {
            Title = "6 位 PIN 配对码",
            Content = panel,
            Width = 380,
            Height = 220,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Owner = this,
            ResizeMode = ResizeMode.NoResize
        };
        _activePinDisplayDialog.Show();
    }

    private void ShowPinInputDialog(string peerName, string sessionId)
    {
        ClosePairingDialogs();
        var panel = new StackPanel { Margin = new Thickness(20) };
        panel.Children.Add(new TextBlock { Text = $"请输入「{peerName}」屏幕上显示的 6 位配对码：", TextWrapping = TextWrapping.Wrap });
        var box = new System.Windows.Controls.TextBox
        {
            FontSize = 22,
            FontFamily = new System.Windows.Media.FontFamily("Consolas"),
            HorizontalContentAlignment = System.Windows.HorizontalAlignment.Center,
            Margin = new Thickness(0, 12, 0, 6),
            MaxLength = 6
        };
        _pinInputErrorLabel = new TextBlock { Foreground = System.Windows.Media.Brushes.Red, FontSize = 12, Margin = new Thickness(0, 0, 0, 10) };

        var btnRow = new StackPanel { Orientation = System.Windows.Controls.Orientation.Horizontal, HorizontalAlignment = System.Windows.HorizontalAlignment.Right };
        var cancelBtn = new System.Windows.Controls.Button { Content = "取消", Padding = new Thickness(12, 5, 12, 5), Margin = new Thickness(0, 0, 8, 0) };
        var okBtn = new System.Windows.Controls.Button { Content = "确认配对", Padding = new Thickness(12, 5, 12, 5), IsDefault = true };

        cancelBtn.Click += (_, _) =>
        {
            LanHubNative.CallWithUtf8(sessionId, ptr => LanHubNative.lanhub_cancel_pair(_handle, ptr));
            ClosePairingDialogs();
        };
        okBtn.Click += (_, _) =>
        {
            string pin = new string(box.Text.Where(char.IsDigit).ToArray());
            if (pin.Length != 6)
            {
                _pinInputErrorLabel.Text = "请输入 6 位数字";
                return;
            }
            IntPtr sPtr = Marshal.StringToCoTaskMemUTF8(sessionId);
            IntPtr pPtr = Marshal.StringToCoTaskMemUTF8(pin);
            try { LanHubNative.lanhub_submit_pair_pin(_handle, sPtr, pPtr); }
            finally { Marshal.FreeCoTaskMem(sPtr); Marshal.FreeCoTaskMem(pPtr); }
        };

        btnRow.Children.Add(cancelBtn);
        btnRow.Children.Add(okBtn);
        panel.Children.Add(box);
        panel.Children.Add(_pinInputErrorLabel);
        panel.Children.Add(btnRow);

        _activePinInputDialog = new Window
        {
            Title = "输入配对码",
            Content = panel,
            Width = 380,
            Height = 230,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Owner = this,
            ResizeMode = ResizeMode.NoResize
        };
        _activePinInputDialog.Show();
        box.Focus();
    }

    private void ClosePairingDialogs()
    {
        _activePinDisplayDialog?.Close();
        _activePinDisplayDialog = null;
        _activePinInputDialog?.Close();
        _activePinInputDialog = null;
        _pinInputErrorLabel = null;
    }

    private void OnScanClick(object sender, RoutedEventArgs e)
    {
        if (_handle != IntPtr.Zero) LanHubNative.lanhub_trigger_scan(_handle);
    }

    private void RefreshRelayButtonFromCore()
    {
        if (_handle == IntPtr.Zero) return;
        string json = Marshal.PtrToStringUTF8(LanHubNative.lanhub_get_relay_config_json(_handle)) ?? "{}";
        UpdateRelayButtonFromJson(json);
    }

    private void UpdateRelayButtonFromJson(string json)
    {
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            bool enabled = root.TryGetProperty("enabled", out var en) && en.GetBoolean();
            bool connected = root.TryGetProperty("connected", out var cn) && cn.GetBoolean();
            RelayConfigBtn.Content = connected ? "中继:已连" : (enabled ? "中继:连接中" : "中继服务器");
        }
        catch { }
    }

    private void OnRelayConfigClick(object sender, RoutedEventArgs e)
    {
        if (_handle == IntPtr.Zero) return;
        string curHost = "", curToken = "", curStatus = "未配置（仅局域网）";
        ushort curPort = 53320;
        bool curEnabled = false;
        try
        {
            string json = Marshal.PtrToStringUTF8(LanHubNative.lanhub_get_relay_config_json(_handle)) ?? "{}";
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            curEnabled = root.TryGetProperty("enabled", out var en) && en.GetBoolean();
            curHost = root.TryGetProperty("host", out var h) ? h.GetString() ?? "" : "";
            int p = root.TryGetProperty("port", out var pt) ? pt.GetInt32() : 53320;
            curPort = (p > 0 && p <= 65535) ? (ushort)p : (ushort)53320;
            curToken = root.TryGetProperty("token", out var tk) ? tk.GetString() ?? "" : "";
            curStatus = root.TryGetProperty("status", out var st) ? st.GetString() ?? curStatus : curStatus;
        }
        catch { }

        var panel = new StackPanel { Margin = new Thickness(18) };
        panel.Children.Add(new TextBlock
        {
            Text = "默认仅使用局域网直连。配置中继服务器 IP 与端口后将额外接入跨网设备（同局域网仍优先直连）。",
            TextWrapping = TextWrapping.Wrap,
            FontSize = 12,
            Margin = new Thickness(0, 0, 0, 8)
        });
        panel.Children.Add(new TextBlock { Text = $"当前状态：{curStatus}", FontSize = 12, FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 0, 0, 10) });

        panel.Children.Add(new TextBlock { Text = "服务器 IP 或域名：", FontSize = 12 });
        var hostBox = new System.Windows.Controls.TextBox { Text = curHost, Margin = new Thickness(0, 4, 0, 8), Padding = new Thickness(6, 4, 6, 4) };
        panel.Children.Add(hostBox);

        panel.Children.Add(new TextBlock { Text = "端口（默认 53320）：", FontSize = 12 });
        var portBox = new System.Windows.Controls.TextBox { Text = curPort.ToString(), Margin = new Thickness(0, 4, 0, 8), Padding = new Thickness(6, 4, 6, 4) };
        panel.Children.Add(portBox);

        panel.Children.Add(new TextBlock { Text = "接入密钥 Token（可选，与服务端 --token 一致）：", FontSize = 12 });
        var tokenBox = new System.Windows.Controls.TextBox { Text = curToken, Margin = new Thickness(0, 4, 0, 14), Padding = new Thickness(6, 4, 6, 4) };
        panel.Children.Add(tokenBox);

        var btnRow = new StackPanel { Orientation = System.Windows.Controls.Orientation.Horizontal, HorizontalAlignment = System.Windows.HorizontalAlignment.Right };
        var dlg = new Window
        {
            Title = "远程中继服务器设置",
            Content = panel,
            Width = 430,
            Height = 350,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Owner = this,
            ResizeMode = ResizeMode.NoResize
        };

        void Apply(string h, ushort port, string t)
        {
            IntPtr hPtr = Marshal.StringToCoTaskMemUTF8(h);
            IntPtr tPtr = Marshal.StringToCoTaskMemUTF8(t);
            try { LanHubNative.lanhub_set_relay_config(_handle, hPtr, port, tPtr); }
            finally { Marshal.FreeCoTaskMem(hPtr); Marshal.FreeCoTaskMem(tPtr); }
            RefreshRelayButtonFromCore();
            ShowBanner(string.IsNullOrWhiteSpace(h) ? "已清除中继（恢复仅局域网）" : $"已保存中继 {h}:{port}（局域网保持启用）");
            dlg.Close();
        }

        if (curEnabled)
        {
            var clearBtn = new System.Windows.Controls.Button { Content = "清除（仅局域网）", Padding = new Thickness(10, 5, 10, 5), Margin = new Thickness(0, 0, 8, 0) };
            clearBtn.Click += (_, _) => Apply("", 0, "");
            btnRow.Children.Add(clearBtn);
        }
        var cancelBtn = new System.Windows.Controls.Button { Content = "取消", Padding = new Thickness(12, 5, 12, 5), Margin = new Thickness(0, 0, 8, 0) };
        cancelBtn.Click += (_, _) => dlg.Close();
        var okBtn = new System.Windows.Controls.Button { Content = "保存并连接", Padding = new Thickness(12, 5, 12, 5), IsDefault = true };
        okBtn.Click += (_, _) =>
        {
            string h = hostBox.Text.Trim();
            if (string.IsNullOrEmpty(h)) return;
            ushort p = ushort.TryParse(portBox.Text.Trim(), out ushort parsed) && parsed > 0 ? parsed : (ushort)53320;
            Apply(h, p, tokenBox.Text.Trim());
        };
        btnRow.Children.Add(cancelBtn);
        btnRow.Children.Add(okBtn);
        panel.Children.Add(btnRow);

        dlg.ShowDialog();
    }

    private void OnPairPeerClick(object sender, RoutedEventArgs e)
    {
        if (_handle == IntPtr.Zero || sender is not System.Windows.Controls.Button b || b.Tag is not string peerId) return;
        LanHubNative.CallWithUtf8(peerId, ptr => LanHubNative.lanhub_start_pair(_handle, ptr));
    }

    private void OnRemoteControlPeerClick(object sender, RoutedEventArgs e)
    {
        if (_handle == IntPtr.Zero || sender is not System.Windows.Controls.Button b || b.Tag is not PeerRow peer) return;
        StartControllingPeer(peer);
    }

    private void OnCoreVideo(IntPtr peerDeviceId, ushort width, ushort height, byte codec, byte isKeyframe, IntPtr data, nuint len, IntPtr userData)
    {
        var viewer = _viewerWindow;
        if (viewer == null || data == IntPtr.Zero || len == 0 || codec != LanHubNative.CODEC_JPEG) return;
        string pid = Marshal.PtrToStringUTF8(peerDeviceId) ?? "";
        if (!string.Equals(pid, viewer.PeerId, StringComparison.Ordinal)) return;
        var buf = new byte[(int)len];
        Marshal.Copy(data, buf, 0, buf.Length);
        viewer.UpdateJpegFrame(buf);
    }

    private void HandleRemoteSessionEvent(JsonElement root)
    {
        string action = root.TryGetProperty("action", out var a) ? a.GetString() ?? "" : "";
        string peerId = root.TryGetProperty("peer_id", out var pid) ? pid.GetString() ?? "" : "";
        string peerName = root.TryGetProperty("peer_name", out var pn) ? pn.GetString() ?? "对端" : "对端";
        int maxFps = root.TryGetProperty("max_fps", out var fps) ? fps.GetInt32() : 15;
        int maxWidth = root.TryGetProperty("max_width", out var mw) ? mw.GetInt32() : 1280;

        if (action == "start")
        {
            if (AllowUnattendedRemoteCheck.IsChecked != true)
            {
                AppendLog("WARN", $"Remote start from {peerName} ignored (disabled by checkbox)");
                return;
            }
            _activeHostPeerId = peerId;
            _remoteToast.Show($"正在被 {peerName} 远程控制");
            ShowBanner($"正在被 {peerName} 远程控制");
            IntPtr h = _handle;
            _screenHost.Start(maxFps, maxWidth, (w, ht, jpeg) =>
            {
                if (h == IntPtr.Zero) return;
                LanHubNative.CallWithUtf8(peerId, ptr =>
                    LanHubNative.lanhub_remote_send_video_frame(h, ptr, w, ht, LanHubNative.CODEC_JPEG, 1, jpeg, (nuint)jpeg.Length)
                );
            });
        }
        else if (action == "stop")
        {
            if (_activeHostPeerId == peerId)
            {
                StopHostingScreen();
                ShowBanner($"{peerName} 已断开远程控制");
            }
            if (_viewerWindow != null && _viewerWindow.PeerId == peerId)
            {
                var w = _viewerWindow;
                _viewerWindow = null;
                try { w.Close(); } catch { }
            }
        }
    }

    private void StopHostingScreen()
    {
        _screenHost.Stop();
        _activeHostPeerId = null;
        _remoteToast.Hide();
    }

    private void StartControllingPeer(PeerRow peer)
    {
        if (_handle == IntPtr.Zero) return;
        try { _viewerWindow?.Close(); } catch { }

        string peerId = peer.DeviceId;
        var win = new WindowsRemoteViewerWindow(
            peerId: peerId,
            peerName: peer.DeviceName,
            peerOs: peer.Os,
            onPointer: (action, nx, ny, dx, dy) => SendRemoteInputJson(peerId, JsonSerializer.Serialize(new { kind = "pointer", action, nx, ny, dx, dy })),
            onKey: key => SendRemoteInputJson(peerId, JsonSerializer.Serialize(new { kind = "key", action = "press", key })),
            onText: text => SendRemoteInputJson(peerId, JsonSerializer.Serialize(new { kind = "key", action = "text", text })),
            onSystem: action => SendRemoteInputJson(peerId, JsonSerializer.Serialize(new { kind = "system", action })),
            onDisconnect: () =>
            {
                if (_handle != IntPtr.Zero)
                {
                    LanHubNative.CallWithUtf8(peerId, ptr => LanHubNative.lanhub_remote_request_stop(_handle, ptr));
                }
                if (_viewerWindow?.PeerId == peerId) _viewerWindow = null;
            }
        )
        {
            Owner = this
        };
        _viewerWindow = win;
        win.Show();
        LanHubNative.CallWithUtf8(peerId, ptr =>
            LanHubNative.lanhub_remote_request_start_codec(_handle, ptr, 15, 1280, 3000, LanHubNative.CODEC_JPEG)
        );
    }

    private void SendRemoteInputJson(string peerId, string inputJson)
    {
        if (_handle == IntPtr.Zero) return;
        IntPtr pPtr = Marshal.StringToCoTaskMemUTF8(peerId);
        IntPtr jPtr = Marshal.StringToCoTaskMemUTF8(inputJson);
        try { LanHubNative.lanhub_remote_send_input(_handle, pPtr, jPtr); }
        finally { Marshal.FreeCoTaskMem(pPtr); Marshal.FreeCoTaskMem(jPtr); }
    }

    private void OnUnpairPeerClick(object sender, RoutedEventArgs e)
    {
        if (_handle == IntPtr.Zero || sender is not System.Windows.Controls.Button b || b.Tag is not string peerId) return;
        LanHubNative.CallWithUtf8(peerId, ptr => LanHubNative.lanhub_unpair(_handle, ptr));
    }

    private void OnSendImagePeerClick(object sender, RoutedEventArgs e)
    {
        if (sender is System.Windows.Controls.Button b && b.Tag is string peerId)
        {
            PickAndSendImages(peerId);
        }
    }

    private void OnSendImagesAllClick(object sender, RoutedEventArgs e) => PickAndSendImages("");

    private void PickAndSendImages(string peerId)
    {
        if (_handle == IntPtr.Zero) return;
        var dlg = new Microsoft.Win32.OpenFileDialog
        {
            Multiselect = true,
            Filter = "图片文件|*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.gif|所有文件|*.*"
        };
        if (dlg.ShowDialog() != true) return;
        foreach (string file in dlg.FileNames)
        {
            IntPtr pidPtr = string.IsNullOrEmpty(peerId) ? IntPtr.Zero : Marshal.StringToCoTaskMemUTF8(peerId);
            IntPtr pathPtr = Marshal.StringToCoTaskMemUTF8(file);
            IntPtr namePtr = Marshal.StringToCoTaskMemUTF8(Path.GetFileName(file));
            try
            {
                LanHubNative.lanhub_send_image_file(_handle, pidPtr, pathPtr, namePtr);
            }
            finally
            {
                if (pidPtr != IntPtr.Zero) Marshal.FreeCoTaskMem(pidPtr);
                Marshal.FreeCoTaskMem(pathPtr);
                Marshal.FreeCoTaskMem(namePtr);
            }
        }
    }

    private void OnPushClipboardClick(object sender, RoutedEventArgs e)
    {
        if (_handle == IntPtr.Zero) return;
        try
        {
            if (System.Windows.Clipboard.ContainsText())
            {
                string text = System.Windows.Clipboard.GetText();
                _lastLocalClipText = text;
                SendClipboardTextInternal(text);
                return;
            }
            if (System.Windows.Clipboard.ContainsImage())
            {
                var bmp = System.Windows.Clipboard.GetImage();
                if (bmp != null)
                {
                    var enc = new PngBitmapEncoder();
                    enc.Frames.Add(BitmapFrame.Create(bmp));
                    using var ms = new MemoryStream();
                    enc.Save(ms);
                    var bytes = ms.ToArray();
                    LanHubNative.lanhub_send_clipboard_image(_handle, bytes, (nuint)bytes.Length);
                    ShowBanner($"已发送剪贴板图片 ({bytes.Length / 1024} KB)");
                }
            }
        }
        catch (Exception ex)
        {
            AppendLog("ERROR", $"Clipboard read error: {ex.Message}");
        }
    }

    private void OnApplyClipClick(object sender, RoutedEventArgs e)
    {
        if (sender is System.Windows.Controls.Button b && b.Tag is ClipboardRow row)
        {
            ApplyClipboardRow(row);
        }
    }

    private void OnOpenFolderClick(object sender, RoutedEventArgs e)
    {
        if (sender is System.Windows.Controls.Button b && b.Tag is string path && !string.IsNullOrEmpty(path))
        {
            string? dir = Path.GetDirectoryName(path);
            if (!string.IsNullOrEmpty(dir) && Directory.Exists(dir))
            {
                Process.Start(new ProcessStartInfo("explorer.exe", $"/select,\"{path}\"") { UseShellExecute = true });
            }
        }
    }

    private void OnCopyLogsClick(object sender, RoutedEventArgs e)
    {
        System.Windows.Clipboard.SetText(_logBuilder.ToString());
        ShowBanner("已复制全部日志");
    }

    private void ShowBanner(string text)
    {
        BannerText.Text = text;
        BannerBorder.Visibility = Visibility.Visible;
    }

    private void AppendLog(string level, string msg)
    {
        _logBuilder.AppendLine($"[{DateTime.Now:HH:mm:ss}] [{level}] {msg}");
        LogsBox.Text = _logBuilder.ToString();
        LogsBox.ScrollToEnd();
    }
}
