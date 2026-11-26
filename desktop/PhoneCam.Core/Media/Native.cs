using System.Runtime.InteropServices;

namespace PhoneCam.Core.Media;

/// <summary>P/Invoke surface of PhoneCamNative.dll (desktop/native/include/phonecam_native.h).</summary>
internal static unsafe class Native
{
    private const string Dll = "PhoneCamNative.dll";

    [DllImport(Dll)] public static extern int pcn_decoder_create(out IntPtr decoder);
    [DllImport(Dll)] public static extern void pcn_decoder_destroy(IntPtr decoder);
    [DllImport(Dll)] public static extern int pcn_decoder_decode(IntPtr decoder, byte* data, int size, long ptsUs);
    [DllImport(Dll)]
    public static extern int pcn_decoder_get_frame(IntPtr decoder, byte* nv12, int capacity, out int width,
        out int height, out long ptsUs);
    [DllImport(Dll)] public static extern int pcn_decoder_flush(IntPtr decoder);

    [DllImport(Dll)] public static extern void pcn_nv12_to_bgra(byte* nv12, int width, int height, byte* bgra, int stride);
    [DllImport(Dll)]
    public static extern int pcn_nv12_transform(byte* src, int width, int height, int rotation, int mirror, byte* dst,
        out int outWidth, out int outHeight);

    [DllImport(Dll, CharSet = CharSet.Unicode)]
    public static extern int pcn_mdns_register(string instanceName, ushort port, string serverId, out IntPtr mdns);
    [DllImport(Dll)] public static extern void pcn_mdns_unregister(IntPtr mdns);

    [DllImport(Dll)] public static extern int pcn_vcam_create(out IntPtr camera);
    [DllImport(Dll)] public static extern void pcn_vcam_destroy(IntPtr camera);

    [DllImport(Dll)] public static extern int pcn_camfeed_create(out IntPtr feed);
    [DllImport(Dll)] public static extern void pcn_camfeed_destroy(IntPtr feed);
    [DllImport(Dll)] public static extern int pcn_camfeed_publish(IntPtr feed, byte* nv12, int width, int height);

    public const int S_OK = 0;
    public const int S_FALSE = 1;
    public const int ERROR_INSUFFICIENT_BUFFER_HR = unchecked((int)0x8007007A);
}

/// <summary>A decoded NV12 frame. Buffers are reused, so copy anything you need to keep.</summary>
public sealed class Nv12Frame
{
    public byte[] Data = [];
    public int Width;
    public int Height;
    /// <summary>Phone capture time (phone clock, µs).</summary>
    public long CaptureTimeUs;
}

public sealed unsafe class H264Decoder : IDisposable
{
    private IntPtr _handle;

    public H264Decoder()
    {
        Marshal.ThrowExceptionForHR(Native.pcn_decoder_create(out _handle));
    }

    /// <summary>Decodes one access unit. Returns the HRESULT (negative = decode error).</summary>
    public int Decode(ReadOnlySpan<byte> accessUnit, long ptsUs)
    {
        fixed (byte* p = accessUnit) return Native.pcn_decoder_decode(_handle, p, accessUnit.Length, ptsUs);
    }

    public bool TryGetFrame(Nv12Frame frame)
    {
        for (;;)
        {
            int hr;
            fixed (byte* p = frame.Data)
                hr = Native.pcn_decoder_get_frame(_handle, p, frame.Data.Length, out frame.Width, out frame.Height,
                    out frame.CaptureTimeUs);
            if (hr == Native.S_OK) return true;
            if (hr == Native.S_FALSE) return false;
            if (hr == Native.ERROR_INSUFFICIENT_BUFFER_HR)
            {
                frame.Data = new byte[frame.Width * frame.Height * 3 / 2];
                continue;
            }
            Marshal.ThrowExceptionForHR(hr);
        }
    }

    public void Flush() => Native.pcn_decoder_flush(_handle);

    public void Dispose()
    {
        if (_handle != IntPtr.Zero) Native.pcn_decoder_destroy(_handle);
        _handle = IntPtr.Zero;
    }
}

/// <summary>
/// The "PhoneCam" camera device itself. It exists while this object lives (and Windows removes
/// it if the process dies). Created on a thread-pool (MTA) thread.
/// </summary>
public sealed class VirtualCameraDevice : IDisposable
{
    private IntPtr _handle;

    private VirtualCameraDevice(IntPtr handle) => _handle = handle;

    /// <summary>Returns the device, or an error message (e.g. camera DLL not installed).</summary>
    public static async Task<(VirtualCameraDevice? Device, string? Error)> CreateAsync()
    {
        return await Task.Run(() =>
        {
            int hr = Native.pcn_vcam_create(out var handle);
            if (hr >= 0) return (new VirtualCameraDevice(handle), (string?)null);
            string error = hr == unchecked((int)0x80040154)
                ? "virtual camera not installed (run desktop\\native\\install.ps1)"
                : $"virtual camera failed (0x{hr:X8})";
            return ((VirtualCameraDevice?)null, error);
        });
    }

    public void Dispose()
    {
        var handle = Interlocked.Exchange(ref _handle, IntPtr.Zero);
        if (handle != IntPtr.Zero) Task.Run(() => Native.pcn_vcam_destroy(handle)).Wait();
    }
}

/// <summary>Feeds frames to the PhoneCam virtual camera.</summary>
public sealed unsafe class VirtualCameraFeed : IDisposable
{
    private IntPtr _handle;

    public VirtualCameraFeed()
    {
        Marshal.ThrowExceptionForHR(Native.pcn_camfeed_create(out _handle));
    }

    /// <summary>True if an app is using the camera and the frame was handed over.</summary>
    public bool Publish(Nv12Frame frame)
    {
        fixed (byte* p = frame.Data) return Native.pcn_camfeed_publish(_handle, p, frame.Width, frame.Height) == Native.S_OK;
    }

    public void Dispose()
    {
        if (_handle != IntPtr.Zero) Native.pcn_camfeed_destroy(_handle);
        _handle = IntPtr.Zero;
    }
}

public static unsafe class ColorConvert
{
    /// <summary>Rotates/mirrors <paramref name="src"/> into <paramref name="dst"/> (capture time is copied).</summary>
    public static void Transform(Nv12Frame src, int rotation, bool mirror, Nv12Frame dst)
    {
        int size = src.Width * src.Height * 3 / 2;
        if (dst.Data.Length < size) dst.Data = new byte[size];
        fixed (byte* s = src.Data)
        fixed (byte* d = dst.Data)
            Marshal.ThrowExceptionForHR(Native.pcn_nv12_transform(s, src.Width, src.Height, rotation, mirror ? 1 : 0, d,
                out dst.Width, out dst.Height));
        dst.CaptureTimeUs = src.CaptureTimeUs;
    }

    /// <summary>NV12 -> BGRA32 (stride = width * 4). Resizes <paramref name="bgra"/> if needed.</summary>
    public static void Nv12ToBgra(Nv12Frame frame, ref byte[] bgra)
    {
        int needed = frame.Width * frame.Height * 4;
        if (bgra.Length != needed) bgra = new byte[needed];
        fixed (byte* src = frame.Data)
        fixed (byte* dst = bgra)
            Native.pcn_nv12_to_bgra(src, frame.Width, frame.Height, dst, frame.Width * 4);
    }
}
