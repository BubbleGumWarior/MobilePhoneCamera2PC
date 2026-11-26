using System.Buffers.Binary;
using System.Text;

namespace BubbleLink.Core.Protocol;

/// <summary>Message types; see protocol/PROTOCOL.md.</summary>
public enum MessageType : byte
{
    Hello = 0x01,
    Pair = 0x02,
    AuthResult = 0x03,
    Capabilities = 0x04,
    CodecConfig = 0x10,
    Video = 0x11,
    Orientation = 0x12,
    Modes = 0x13,
    KeyframeRequest = 0x20,
    SetMode = 0x21,
    Ping = 0x30,
    Pong = 0x31,
    Stats = 0x40,
}

/// <summary>A resolution/frame-rate combination a phone can stream.</summary>
public sealed record PhoneMode(int Width, int Height, int Fps, bool Hevc, bool HighSpeed)
{
    public string Label => $"{(Height == 2160 ? "4K" : Height + "p")} · {Fps} fps · {(Hevc ? "HEVC" : "H.264")}";
    public override string ToString() => Label;
}

/// <summary>How the PC must transform frames to show them upright.</summary>
public readonly record struct FrameOrientation(int RotationDegrees, bool Mirror)
{
    public bool IsIdentity => RotationDegrees == 0 && !Mirror;
}

/// <summary>Phone-side health, sent once a second.</summary>
public sealed record PhoneStats(int EncoderLatencyMs, double BatteryTempC, int BatteryPercent, int ThermalStatus,
    long BitrateBps, int DroppedFrames)
{
    public string ThermalText => ThermalStatus switch
    {
        0 => "normal",
        1 => "light",
        2 => "moderate",
        3 => "severe",
        4 => "critical",
        5 => "emergency",
        6 => "shutdown",
        _ => "?",
    };
}

public sealed record CodecConfig(byte Codec, int Width, int Height, int Fps, byte[] ParameterSets)
{
    public const byte H264 = 1;
    public const byte Hevc = 2;

    public string CodecName => Codec == Hevc ? "HEVC" : "H.264";
}

/// <summary>What the PC can take: decodable codecs (bit 0 H.264, bit 1 HEVC) and limits.</summary>
public sealed record ServerCapabilities(int CodecMask, int MaxWidth, int MaxHeight, int MaxFps);

public enum AuthCode : byte
{
    Accepted = 0,
    NotPaired = 1,
    BadPairingCode = 2,
    UnsupportedVersion = 3,
    ServerFull = 4,
}

/// <summary>Builders and parsers for message payloads.</summary>
public static class Messages
{
    public const ushort ProtocolVersion = 2;

    public static byte[] Pair(string code) => Encoding.UTF8.GetBytes(code);

    public static string ParsePair(ReadOnlySpan<byte> p) => Encoding.UTF8.GetString(p);

    public static byte[] AuthResult(AuthCode code, string serverName)
    {
        var name = Encoding.UTF8.GetBytes(serverName);
        var p = new byte[1 + name.Length];
        p[0] = (byte)code;
        name.CopyTo(p, 1);
        return p;
    }

    public static (AuthCode Code, string ServerName) ParseAuthResult(ReadOnlySpan<byte> p)
    {
        if (p.Length < 1) throw new InvalidDataException("AUTH_RESULT too short");
        return ((AuthCode)p[0], Encoding.UTF8.GetString(p[1..]));
    }

    public static byte[] Hello(string deviceName)
    {
        var name = Encoding.UTF8.GetBytes(deviceName);
        var p = new byte[2 + name.Length];
        BinaryPrimitives.WriteUInt16LittleEndian(p, ProtocolVersion);
        name.CopyTo(p, 2);
        return p;
    }

    public static (ushort Version, string Name) ParseHello(ReadOnlySpan<byte> p)
    {
        if (p.Length < 2) throw new InvalidDataException("HELLO too short");
        return (BinaryPrimitives.ReadUInt16LittleEndian(p), Encoding.UTF8.GetString(p[2..]));
    }

    public static byte[] CodecConfig(CodecConfig c)
    {
        var p = new byte[7 + c.ParameterSets.Length];
        p[0] = c.Codec;
        BinaryPrimitives.WriteUInt16LittleEndian(p.AsSpan(1), (ushort)c.Width);
        BinaryPrimitives.WriteUInt16LittleEndian(p.AsSpan(3), (ushort)c.Height);
        BinaryPrimitives.WriteUInt16LittleEndian(p.AsSpan(5), (ushort)c.Fps);
        c.ParameterSets.CopyTo(p, 7);
        return p;
    }

    public static CodecConfig ParseCodecConfig(ReadOnlySpan<byte> p)
    {
        if (p.Length < 7) throw new InvalidDataException("CODEC_CONFIG too short");
        return new CodecConfig(p[0],
            BinaryPrimitives.ReadUInt16LittleEndian(p[1..]),
            BinaryPrimitives.ReadUInt16LittleEndian(p[3..]),
            BinaryPrimitives.ReadUInt16LittleEndian(p[5..]),
            p[7..].ToArray());
    }

    public const int VideoHeaderSize = 9;

    public static byte[] Video(long captureTimeUs, bool keyframe, ReadOnlySpan<byte> accessUnit)
    {
        var p = new byte[VideoHeaderSize + accessUnit.Length];
        BinaryPrimitives.WriteInt64LittleEndian(p, captureTimeUs);
        p[8] = keyframe ? (byte)1 : (byte)0;
        accessUnit.CopyTo(p.AsSpan(VideoHeaderSize));
        return p;
    }

    public static (long CaptureTimeUs, bool Keyframe) ParseVideoHeader(ReadOnlySpan<byte> p)
    {
        if (p.Length < VideoHeaderSize) throw new InvalidDataException("VIDEO too short");
        return (BinaryPrimitives.ReadInt64LittleEndian(p), (p[8] & 1) != 0);
    }

    public static byte[] Capabilities(ServerCapabilities c)
    {
        var p = new byte[7];
        p[0] = (byte)c.CodecMask;
        BinaryPrimitives.WriteUInt16LittleEndian(p.AsSpan(1), (ushort)c.MaxWidth);
        BinaryPrimitives.WriteUInt16LittleEndian(p.AsSpan(3), (ushort)c.MaxHeight);
        BinaryPrimitives.WriteUInt16LittleEndian(p.AsSpan(5), (ushort)c.MaxFps);
        return p;
    }

    public static ServerCapabilities ParseCapabilities(ReadOnlySpan<byte> p)
    {
        if (p.Length < 7) throw new InvalidDataException("CAPABILITIES too short");
        return new ServerCapabilities(p[0], BinaryPrimitives.ReadUInt16LittleEndian(p[1..]),
            BinaryPrimitives.ReadUInt16LittleEndian(p[3..]), BinaryPrimitives.ReadUInt16LittleEndian(p[5..]));
    }

    public static byte[] Modes(IReadOnlyList<PhoneMode> modes, int current)
    {
        var p = new byte[2 + modes.Count * 6];
        p[0] = (byte)modes.Count;
        for (int i = 0; i < modes.Count; i++)
        {
            var m = modes[i];
            var e = p.AsSpan(1 + i * 6);
            BinaryPrimitives.WriteUInt16LittleEndian(e, (ushort)m.Width);
            BinaryPrimitives.WriteUInt16LittleEndian(e[2..], (ushort)m.Height);
            e[4] = (byte)m.Fps;
            e[5] = (byte)((m.Hevc ? 1 : 0) | (m.HighSpeed ? 2 : 0));
        }
        p[^1] = (byte)(current < 0 ? 255 : current);
        return p;
    }

    public static (List<PhoneMode> Modes, int Current) ParseModes(ReadOnlySpan<byte> p)
    {
        if (p.Length < 2) throw new InvalidDataException("MODES too short");
        int count = p[0];
        if (p.Length < 2 + count * 6) throw new InvalidDataException("MODES truncated");
        var modes = new List<PhoneMode>(count);
        for (int i = 0; i < count; i++)
        {
            var e = p.Slice(1 + i * 6, 6);
            modes.Add(new PhoneMode(BinaryPrimitives.ReadUInt16LittleEndian(e), BinaryPrimitives.ReadUInt16LittleEndian(e[2..]),
                e[4], (e[5] & 1) != 0, (e[5] & 2) != 0));
        }
        int current = p[1 + count * 6];
        return (modes, current == 255 ? -1 : current);
    }

    public static byte[] SetMode(int height, int fps)
    {
        var p = new byte[3];
        BinaryPrimitives.WriteUInt16LittleEndian(p, (ushort)height);
        p[2] = (byte)fps;
        return p;
    }

    public static byte[] Orientation(FrameOrientation o)
    {
        var p = new byte[3];
        BinaryPrimitives.WriteUInt16LittleEndian(p, (ushort)o.RotationDegrees);
        p[2] = o.Mirror ? (byte)1 : (byte)0;
        return p;
    }

    public static FrameOrientation ParseOrientation(ReadOnlySpan<byte> p)
    {
        if (p.Length < 3) throw new InvalidDataException("ORIENTATION too short");
        int rotation = BinaryPrimitives.ReadUInt16LittleEndian(p);
        if (rotation is not (0 or 90 or 180 or 270)) throw new InvalidDataException($"bad rotation {rotation}");
        return new FrameOrientation(rotation, (p[2] & 1) != 0);
    }

    public static byte[] Stats(PhoneStats s)
    {
        var p = new byte[14];
        BinaryPrimitives.WriteUInt16LittleEndian(p, (ushort)s.EncoderLatencyMs);
        BinaryPrimitives.WriteInt16LittleEndian(p.AsSpan(2), (short)Math.Round(s.BatteryTempC * 10));
        p[4] = (byte)s.BatteryPercent;
        p[5] = (byte)s.ThermalStatus;
        BinaryPrimitives.WriteUInt32LittleEndian(p.AsSpan(6), (uint)s.BitrateBps);
        BinaryPrimitives.WriteUInt16LittleEndian(p.AsSpan(10), (ushort)s.DroppedFrames);
        return p;
    }

    public static PhoneStats ParseStats(ReadOnlySpan<byte> p)
    {
        if (p.Length < 12) throw new InvalidDataException("STATS too short");
        return new PhoneStats(
            BinaryPrimitives.ReadUInt16LittleEndian(p),
            BinaryPrimitives.ReadInt16LittleEndian(p[2..]) / 10.0,
            p[4],
            p[5],
            BinaryPrimitives.ReadUInt32LittleEndian(p[6..]),
            BinaryPrimitives.ReadUInt16LittleEndian(p[10..]));
    }

    public static byte[] Ping(long senderTimeUs)
    {
        var p = new byte[8];
        BinaryPrimitives.WriteInt64LittleEndian(p, senderTimeUs);
        return p;
    }

    public static long ParsePing(ReadOnlySpan<byte> p) => BinaryPrimitives.ReadInt64LittleEndian(p);

    public static byte[] Pong(long echoedTimeUs, long responderTimeUs)
    {
        var p = new byte[16];
        BinaryPrimitives.WriteInt64LittleEndian(p, echoedTimeUs);
        BinaryPrimitives.WriteInt64LittleEndian(p.AsSpan(8), responderTimeUs);
        return p;
    }

    public static (long Echoed, long Responder) ParsePong(ReadOnlySpan<byte> p) =>
        (BinaryPrimitives.ReadInt64LittleEndian(p), BinaryPrimitives.ReadInt64LittleEndian(p[8..]));
}
