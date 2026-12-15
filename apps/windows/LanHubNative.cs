using System;
using System.Runtime.InteropServices;

namespace LanHubWindows;

internal static class LanHubNative
{
    public const int OS_WINDOWS = 4;

    public const int EVENT_PEERS_CHANGED = 1;
    public const int EVENT_LOG = 2;
    public const int EVENT_PAIR_PIN_DISPLAY = 3;
    public const int EVENT_PAIR_RESULT = 4;
    public const int EVENT_CLIPBOARD_RECEIVED = 5;
    public const int EVENT_TRANSFER_PROGRESS = 6;
    public const int EVENT_PAIR_INPUT_REQUIRED = 7;
    public const int EVENT_NOTIFICATIONS_RECEIVED = 8;
    public const int EVENT_REMOTE_SESSION = 9;
    public const int EVENT_REMOTE_INPUT = 10;
    public const int EVENT_RELAY_STATUS = 11;

    public const byte CODEC_H264_ANNEXB = 1;
    public const byte CODEC_JPEG = 2;

    [StructLayout(LayoutKind.Sequential)]
    public struct LanhubConfig
    {
        public IntPtr device_id;
        public IntPtr device_name;
        public int os_type;
        public IntPtr data_dir;
        public ushort service_port;
        public ushort discovery_port;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct LanhubLocalStatus
    {
        public int battery_pct;
        public int is_charging;
        public ulong net_rx_bps;
        public ulong net_tx_bps;
        public int unread_notifications;
    }

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate void LanhubEventCallback(int eventType, IntPtr jsonPayload, IntPtr userData);

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate void LanhubVideoCallback(
        IntPtr peerDeviceId,
        ushort width,
        ushort height,
        byte codec,
        byte isKeyframe,
        IntPtr data,
        nuint len,
        IntPtr userData
    );

    private const string DllName = "lanhub_core.dll";

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern IntPtr lanhub_create(ref LanhubConfig config);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern void lanhub_destroy(IntPtr handle);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_start(IntPtr handle);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern void lanhub_stop(IntPtr handle);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern void lanhub_set_event_callback(IntPtr handle, LanhubEventCallback? cb, IntPtr userData);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern void lanhub_set_video_callback(IntPtr handle, LanhubVideoCallback? cb, IntPtr userData);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_remote_request_start_codec(
        IntPtr handle,
        IntPtr peerDeviceId,
        int maxFps,
        int maxWidth,
        int bitrateKbps,
        byte preferCodec
    );

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_remote_request_stop(IntPtr handle, IntPtr peerDeviceId);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_remote_request_keyframe(IntPtr handle, IntPtr peerDeviceId);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_remote_send_video_frame(
        IntPtr handle,
        IntPtr peerDeviceId,
        ushort width,
        ushort height,
        byte codec,
        byte isKeyframe,
        byte[] data,
        nuint len
    );

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_remote_send_input(IntPtr handle, IntPtr peerDeviceId, IntPtr inputJson);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_set_relay_config(IntPtr handle, IntPtr host, ushort port, IntPtr token);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern IntPtr lanhub_get_relay_config_json(IntPtr handle);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern void lanhub_trigger_scan(IntPtr handle);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern void lanhub_update_local_status(IntPtr handle, ref LanhubLocalStatus status);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_start_pair(IntPtr handle, IntPtr peerDeviceId);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_submit_pair_pin(IntPtr handle, IntPtr sessionId, IntPtr pin);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_cancel_pair(IntPtr handle, IntPtr sessionId);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_unpair(IntPtr handle, IntPtr peerDeviceId);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_send_clipboard_text(IntPtr handle, IntPtr text);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_send_clipboard_image(IntPtr handle, byte[] pngBytes, nuint pngLen);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern int lanhub_send_image_file(IntPtr handle, IntPtr peerDeviceId, IntPtr filePath, IntPtr displayName);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern IntPtr lanhub_get_device_id(IntPtr handle);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl)]
    public static extern IntPtr lanhub_get_fingerprint_short(IntPtr handle);

    public static int CallWithUtf8(string? value, Func<IntPtr, int> fn)
    {
        IntPtr ptr = string.IsNullOrEmpty(value) ? IntPtr.Zero : Marshal.StringToCoTaskMemUTF8(value);
        try
        {
            return fn(ptr);
        }
        finally
        {
            if (ptr != IntPtr.Zero) Marshal.FreeCoTaskMem(ptr);
        }
    }
}
