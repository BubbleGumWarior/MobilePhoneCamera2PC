using System.Runtime.InteropServices;

namespace BubbleLink.Core.Media;

/// <summary>P/Invoke surface of BubbleLinkNative.dll (desktop/native/include/bubblelink_native.h).</summary>
internal static unsafe class Native
{
    private const string Dll = "BubbleLinkNative.dll";

    [DllImport(Dll)] public static extern int pcn_decoder_create(int codec, int width, int height, int flags, out IntPtr decoder);
    [DllImport(Dll)] public static extern int pcn_decoder_is_hardware(IntPtr decoder);
    [DllImport(Dll, CharSet = CharSet.Unicode)]
    public static extern void pcn_decoder_adapter(IntPtr decoder, System.Text.StringBuilder name, int capacity);
    [DllImport(Dll)] public static extern void pcn_decoder_take_timing(IntPtr decoder, out long decodeUs, out long copyUs);
    [DllImport(Dll)] public static extern int pcn_decoder_supported_codecs();
    [DllImport(Dll)]
    public static extern void pcn_nv12_to_bgra_scaled(byte* nv12, int width, int height, int factor, byte* bgra, int stride);
    [DllImport(Dll)]
    public static extern void pcn_nv12_fill(byte* canvas, int cw, int ch, int x, int y, int w, int h, byte Y, byte U, byte V);
    [DllImport(Dll)]
    public static extern void pcn_nv12_blit_fit(byte* src, int sw, int sh, byte* canvas, int cw, int ch, int x, int y,
        int w, int h);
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

/// <summary>H.264 or HEVC decoder (GPU when possible). Create and dispose on the same thread.</summary>
public sealed unsafe class VideoDecoder : IDisposable
{
    private IntPtr _handle;

    /// <param name="codec">CodecConfig.H264 or CodecConfig.Hevc</param>
    /// <param name="useGpu">decode on the GPU if possible (else CPU)</param>
    public VideoDecoder(int codec, int width, int height, bool useGpu)
    {
        Codec = codec;
        Marshal.ThrowExceptionForHR(Native.pcn_decoder_create(codec, width, height, useGpu ? 1 : 0, out _handle));
        IsHardware = Native.pcn_decoder_is_hardware(_handle) != 0;
        var name = new System.Text.StringBuilder(128);
        Native.pcn_decoder_adapter(_handle, name, name.Capacity);
        Adapter = name.ToString();
    }

    /// <summary>GPU used for decoding, or "" when decoding on the CPU.</summary>
    public string Adapter { get; }

    public int Codec { get; }
    public bool IsHardware { get; }

    /// <summary>Bitmask of codecs this PC can decode: bit 0 H.264, bit 1 HEVC.</summary>
    public static int SupportedCodecs() => Native.pcn_decoder_supported_codecs();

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

    /// <summary>Microseconds spent decoding and copying frames out since the last call.</summary>
    public (long DecodeUs, long CopyUs) TakeTiming()
    {
        Native.pcn_decoder_take_timing(_handle, out long d, out long c);
        return (d, c);
    }

    public void Dispose()
    {
        if (_handle != IntPtr.Zero) Native.pcn_decoder_destroy(_handle);
        _handle = IntPtr.Zero;
    }
}

/// <summary>
/// The "BubbleLink" camera device itself. It exists while this object lives (and Windows removes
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

/// <summary>Feeds frames to the BubbleLink virtual camera.</summary>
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
        lock (this)  // may be called from session threads and the compositor
        {
            if (_handle == IntPtr.Zero) return false;
            fixed (byte* p = frame.Data) return Native.pcn_camfeed_publish(_handle, p, frame.Width, frame.Height) == Native.S_OK;
        }
    }

    public void Dispose()
    {
        lock (this)
        {
            if (_handle != IntPtr.Zero) Native.pcn_camfeed_destroy(_handle);
            _handle = IntPtr.Zero;
        }
    }
}

/// <summary>Split-screen drawing on an NV12 canvas.</summary>
public static unsafe class Canvas
{
    public static void Fill(Nv12Frame canvas, int x, int y, int w, int h, byte Y, byte U, byte V)
    {
        fixed (byte* c = canvas.Data) Native.pcn_nv12_fill(c, canvas.Width, canvas.Height, x, y, w, h, Y, U, V);
    }

    public static void BlitFit(Nv12Frame src, Nv12Frame canvas, int x, int y, int w, int h)
    {
        fixed (byte* s = src.Data)
        fixed (byte* c = canvas.Data)
            Native.pcn_nv12_blit_fit(s, src.Width, src.Height, c, canvas.Width, canvas.Height, x, y, w, h);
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

    /// <summary>
    /// NV12 -> BGRA32 at 1/<paramref name="factor"/> size (stride = width/factor * 4). Resizes
    /// <paramref name="bgra"/> if needed.
    /// </summary>
    public static void Nv12ToBgraScaled(Nv12Frame frame, int factor, ref byte[] bgra)
    {
        int w = frame.Width / factor, h = frame.Height / factor;
        if (bgra.Length != w * h * 4) bgra = new byte[w * h * 4];
        fixed (byte* src = frame.Data)
        fixed (byte* dst = bgra)
            Native.pcn_nv12_to_bgra_scaled(src, frame.Width, frame.Height, factor, dst, w * 4);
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
