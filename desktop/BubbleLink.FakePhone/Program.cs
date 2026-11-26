// Stand-in for the Android app: streams an Annex-B H.264 file to the desktop app using the
// real protocol (TLS, pairing, video), looping. Lets the PC side be tested without a phone.
//
//   First time:  BubbleLink.FakePhone <file.h264> --pair "<bubblelink://pair?... uri>"   (or --pair-file <path>)
//   Afterwards:  BubbleLink.FakePhone <file.h264>
//   Options:     --host H  --width W  --height H  --fps F  --seconds S  --rotate 0|90|180|270  --mirror 0|1
//                --codec h264|hevc   --id N  (separate identity per N, to run several fake phones at once)
//
// The fake phone keeps its own identity and the paired PC in %LOCALAPPDATA%\BubbleLink\fakephone\.
//
// Make a test file with ffmpeg:
//   ffmpeg -f lavfi -i testsrc2=size=1920x1080:rate=30 -t 10 -c:v libx264 -profile:v baseline
//          -bf 0 -g 60 -tune zerolatency -f h264 test.h264
using System.Net.Security;
using System.Net.Sockets;
using System.Security.Authentication;
using System.Security.Cryptography.X509Certificates;
using System.Web;
using BubbleLink.Core;
using BubbleLink.Core.Net;
using BubbleLink.Core.Protocol;
using BubbleLink.Core.Security;

if (args.Length < 1)
{
    Console.Error.WriteLine("usage: BubbleLink.FakePhone <file.h264> [--pair <uri> | --pair-file <path>] [--host H] [--width W] [--height H] [--fps F] [--seconds S]");
    return 1;
}
string file = args[0];
string? pairUri = null, hostOverride = null;
int width = 1920, height = 1080, fps = 30, seconds = 0, rotate = 0;
bool mirror = false;
byte codec = CodecConfig.H264;
string instance = "";
for (int i = 1; i + 1 < args.Length; i += 2)
{
    string v = args[i + 1];
    switch (args[i])
    {
        case "--rotate": rotate = int.Parse(v); break;
        case "--codec": codec = v.Equals("hevc", StringComparison.OrdinalIgnoreCase) ? CodecConfig.Hevc : CodecConfig.H264; break;
        case "--id": instance = "-" + v; break;
        case "--mirror": mirror = v == "1"; break;
        case "--pair": pairUri = v; break;
        case "--pair-file": pairUri = File.ReadAllText(v).Trim(); break;
        case "--host": hostOverride = v; break;
        case "--width": width = int.Parse(v); break;
        case "--height": height = int.Parse(v); break;
        case "--fps": fps = int.Parse(v); break;
        case "--seconds": seconds = int.Parse(v); break;
    }
}

string dataDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "BubbleLink", "fakephone" + instance);
using var identity = Identity.LoadOrCreate(dataDir, "BubbleLink FakePhone");
string savedPath = Path.Combine(dataDir, "paired-pc.txt");

// Which PC, which fingerprint to pin, and (when pairing) the one-time code.
string serverFp, host;
int port;
string? pairingCode = null;
if (pairUri is not null)
{
    var q = HttpUtility.ParseQueryString(new Uri(pairUri).Query);
    serverFp = q["fp"]!;
    host = q["h"]!.Split(',')[0];
    port = int.Parse(q["p"]!);
    pairingCode = q["t"];
}
else if (File.Exists(savedPath))
{
    var parts = File.ReadAllText(savedPath).Split(' ');
    (serverFp, host, port) = (parts[0], parts[1], int.Parse(parts[2]));
}
else
{
    Console.Error.WriteLine("not paired: pass --pair <uri> first");
    return 1;
}
host = hostOverride ?? host;

var (parameterSets, accessUnits) = AnnexB.Split(File.ReadAllBytes(file), codec == CodecConfig.Hevc);
Console.WriteLine($"{accessUnits.Count} access units, {accessUnits.Count(a => a.Keyframe)} keyframes, " +
                  $"{parameterSets.Length} bytes SPS/PPS");

using var client = new TcpClient { NoDelay = true };
client.Connect(host, port);
var ssl = new SslStream(client.GetStream());
try
{
    ssl.AuthenticateAsClient(new SslClientAuthenticationOptions
    {
        TargetHost = "bubblelink",
        ClientCertificates = [identity],
        LocalCertificateSelectionCallback = (_, _, _, _, _) => identity,
        RemoteCertificateValidationCallback = (_, cert, _, _) => cert is not null && Identity.Fingerprint(cert) == serverFp,
        EnabledSslProtocols = SslProtocols.Tls12 | SslProtocols.Tls13,
        CertificateRevocationCheckMode = X509RevocationMode.NoCheck,
    });
}
catch (AuthenticationException ex)
{
    Console.Error.WriteLine($"TLS failed (wrong PC identity?): {ex.Message}");
    return 2;
}
Console.WriteLine($"TLS {ssl.SslProtocol}, PC identity verified");
using var channel = new MessageChannel(ssl);
channel.Send(MessageType.Hello, Messages.Hello("FakePhone" + instance));
if (pairingCode is not null) channel.Send(MessageType.Pair, Messages.Pair(pairingCode));

var auth = new TaskCompletionSource<AuthCode>();
long keyframeRequests = 0;
var reader = new Thread(() =>
{
    try
    {
        while (channel.TryRead(out var type, out var payload))
        {
            switch (type)
            {
                case MessageType.Hello: Console.WriteLine($"server: {Messages.ParseHello(payload).Name}"); break;
                case MessageType.AuthResult: auth.TrySetResult(Messages.ParseAuthResult(payload).Code); break;
                case MessageType.Capabilities:
                    var caps = Messages.ParseCapabilities(payload);
                    Console.WriteLine($"PC decodes: {((caps.CodecMask & 1) != 0 ? "H.264 " : "")}{((caps.CodecMask & 2) != 0 ? "HEVC" : "")}, up to {caps.MaxWidth}x{caps.MaxHeight}@{caps.MaxFps}");
                    break;
                case MessageType.Ping: channel.Send(MessageType.Pong, Messages.Pong(Messages.ParsePing(payload), MonoClock.NowUs)); break;
                case MessageType.KeyframeRequest: Interlocked.Increment(ref keyframeRequests); break;
                case MessageType.SetMode:
                    Console.WriteLine($"PC asked for {System.Buffers.Binary.BinaryPrimitives.ReadUInt16LittleEndian(payload)}p at {payload[2]} fps");
                    break;
            }
        }
    }
    catch (IOException) { }
    auth.TrySetResult(AuthCode.NotPaired);
}) { IsBackground = true };
reader.Start();

var code = auth.Task.Wait(TimeSpan.FromSeconds(20)) ? auth.Task.Result : AuthCode.NotPaired;
Console.WriteLine($"auth: {code}");
if (code != AuthCode.Accepted) return 3;
if (pairingCode is not null) File.WriteAllText(savedPath, $"{serverFp} {host} {port}");

channel.Send(MessageType.CodecConfig, Messages.CodecConfig(new CodecConfig(codec, width, height, fps, parameterSets)));
using var timerResolution = new HighResolutionTimer();
channel.Send(MessageType.Modes, Messages.Modes([new PhoneMode(width, height, fps, codec == CodecConfig.Hevc, false),
    new PhoneMode(1280, 720, 30, false, false)], 0));
if (rotate != 0 || mirror) channel.Send(MessageType.Orientation, Messages.Orientation(new FrameOrientation(rotate, mirror)));
using var statsTimer = new Timer(_ =>
{
    try { channel.Send(MessageType.Stats, Messages.Stats(new PhoneStats(42, 31.5, 87, 1, 8_000_000, 0))); }
    catch (IOException) { }
}, null, 1000, 1000);
long interval = 1_000_000 / fps, next = MonoClock.NowUs, end = seconds > 0 ? next + seconds * 1_000_000L : long.MaxValue;
int sent = 0;
for (int i = 0; MonoClock.NowUs < end; i = (i + 1) % accessUnits.Count)
{
    var au = accessUnits[i];
    channel.Send(MessageType.Video, Messages.Video(MonoClock.NowUs, au.Keyframe, au.Data));
    if (++sent % (fps * 5) == 0) Console.WriteLine($"sent {sent} frames, keyframe requests {Interlocked.Read(ref keyframeRequests)}");
    next += interval;
    long wait = next - MonoClock.NowUs;
    if (wait > 0) Thread.Sleep(TimeSpan.FromMicroseconds(wait));
}
Console.WriteLine($"done: {sent} frames");
return 0;

/// <summary>Splits an Annex-B stream into SPS/PPS and per-frame access units.</summary>
static class AnnexB
{
    public static (byte[] ParameterSets, List<(byte[] Data, bool Keyframe)> AccessUnits) Split(byte[] stream, bool hevc)
    {
        var nals = new List<(int Start, int End)>();  // including start code
        int pos = FindStart(stream, 0);
        while (pos >= 0)
        {
            int next = FindStart(stream, pos + 3);
            nals.Add((pos, next < 0 ? stream.Length : next));
            pos = next;
        }

        var parameterSets = new MemoryStream();
        var units = new List<(byte[], bool)>();
        var current = new MemoryStream();
        bool currentHasSlice = false, currentIsKey = false;

        void Flush()
        {
            if (currentHasSlice) units.Add((current.ToArray(), currentIsKey));
            current.SetLength(0);
            currentHasSlice = currentIsKey = false;
        }

        foreach (var (start, end) in nals)
        {
            int header = start + (stream[start + 2] == 1 ? 3 : 4);
            var nal = stream.AsSpan(start, end - start);
            // H.264: 1-byte header, type in the low 5 bits; parameter sets 7/8; slices 1 (5 = IDR).
            // HEVC: 2-byte header, type in bits 1..6; parameter sets 32-34; slices 0-31 (16-23 = IRAP).
            int type = hevc ? (stream[header] >> 1) & 0x3F : stream[header] & 0x1F;
            bool isParameterSet = hevc ? type is 32 or 33 or 34 : type is 7 or 8;
            bool isSlice = hevc ? type <= 31 : type is 1 or 5;
            bool isKey = hevc ? type is >= 16 and <= 23 : type == 5;
            int sliceHeader = header + (hevc ? 2 : 1);
            if (isParameterSet)
            {
                if (currentHasSlice) Flush();
                if (units.Count == 0) parameterSets.Write(nal);  // keep the first SPS/PPS
                continue;
            }
            // A frame may have several slices. A new frame starts at a non-slice NAL (SEI, AUD)
            // after slices, or at its first slice: H.264 first_mb_in_slice == 0 (ue(v) "1"), HEVC
            // first_slice_segment_in_pic_flag — either way the leading bit of the slice header.
            bool firstMbZero = isSlice && sliceHeader < end && (stream[sliceHeader] & 0x80) != 0;
            if (currentHasSlice && (!isSlice || firstMbZero)) Flush();
            current.Write(nal);
            if (isSlice)
            {
                currentHasSlice = true;
                currentIsKey |= isKey;
            }
        }
        Flush();
        return (parameterSets.ToArray(), units);
    }

    private static int FindStart(byte[] s, int from)
    {
        for (int i = from; i + 3 <= s.Length; i++)
        {
            if (s[i] == 0 && s[i + 1] == 0)
            {
                if (s[i + 2] == 1) return i > 0 && s[i - 1] == 0 ? i - 1 : i;
                if (i + 3 < s.Length && s[i + 2] == 0 && s[i + 3] == 1) return i;
            }
        }
        return -1;
    }
}
