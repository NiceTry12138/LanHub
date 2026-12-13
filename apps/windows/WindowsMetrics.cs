using System;
using System.Net.NetworkInformation;
using WinForms = System.Windows.Forms;

namespace LanHubWindows;

internal record LocalWinMetrics(int BatteryPct, bool IsCharging, ulong NetRxBps, ulong NetTxBps);

internal sealed class WindowsMetricsCollector
{
    private long _lastRx = -1;
    private long _lastTx = -1;
    private DateTime _lastSample = DateTime.MinValue;

    public LocalWinMetrics Sample()
    {
        int batteryPct = -1;
        bool isCharging = false;
        try
        {
            var ps = WinForms.SystemInformation.PowerStatus;
            if (ps.BatteryChargeStatus != WinForms.BatteryChargeStatus.NoSystemBattery &&
                ps.BatteryChargeStatus != WinForms.BatteryChargeStatus.Unknown &&
                ps.BatteryLifePercent >= 0f && ps.BatteryLifePercent <= 1.0f)
            {
                batteryPct = (int)Math.Round(ps.BatteryLifePercent * 100f);
                isCharging = ps.PowerLineStatus == WinForms.PowerLineStatus.Online;
            }
        }
        catch { }

        ulong rxBps = 0;
        ulong txBps = 0;
        try
        {
            long totalRx = 0;
            long totalTx = 0;
            foreach (var ni in NetworkInterface.GetAllNetworkInterfaces())
            {
                if (ni.OperationalStatus != OperationalStatus.Up) continue;
                if (ni.NetworkInterfaceType == NetworkInterfaceType.Loopback ||
                    ni.NetworkInterfaceType == NetworkInterfaceType.Tunnel) continue;
                var stats = ni.GetIPv4Statistics();
                totalRx += stats.BytesReceived;
                totalTx += stats.BytesSent;
            }

            var now = DateTime.UtcNow;
            if (_lastRx >= 0 && _lastSample != DateTime.MinValue)
            {
                double dt = (now - _lastSample).TotalSeconds;
                if (dt > 0.1)
                {
                    rxBps = totalRx >= _lastRx ? (ulong)((totalRx - _lastRx) / dt) : 0;
                    txBps = totalTx >= _lastTx ? (ulong)((totalTx - _lastTx) / dt) : 0;
                }
            }
            _lastRx = totalRx;
            _lastTx = totalTx;
            _lastSample = now;
        }
        catch { }

        return new LocalWinMetrics(batteryPct, isCharging, rxBps, txBps);
    }

    public static string FormatBps(ulong bps)
    {
        if (bps >= 1024UL * 1024UL) return $"{bps / (1024.0 * 1024.0):F1} MB/s";
        if (bps >= 1024UL) return $"{bps / 1024.0:F1} KB/s";
        return $"{bps} B/s";
    }
}
