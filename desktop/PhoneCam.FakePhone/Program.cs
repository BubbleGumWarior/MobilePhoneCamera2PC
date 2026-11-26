// Stand-in for the Android app: streams an Annex-B H.264 file to the desktop app using the
// real protocol (TLS, pairing, video), looping. Lets the PC side be tested without a phone.
//
//   First time:  PhoneCam.FakePhone <file.h264> --pair "<phonecam://pair?... uri>"   (or --pair-file <path>)
//   Afterwards:  PhoneCam.FakePhone <file.h264>
//   Options:     --host H  --width W  --height H  --fps F  --seconds S  --rotate 0|90|180|270  --mirror 0|1
//
// The fake phone keeps its own identity and the paired PC in %LOCALAPPDATA%\PhoneCam\fakephone\.
//
// Make a test file with ffmpeg:
//   ffmpeg -f lavfi -i testsrc2=size=1920x1080:rate=30 -t 10 -c:v libx264 -profile:v baseline
//          -bf 0 -g 60 -tune zerolatency -f h264 test.h264
using System.Net.Security;
using System.Net.Sockets;
using System.Security.Authentication;
using System.Security.Cryptography.X509Certificates;
using System.Web;
using PhoneCam.Core;
using PhoneCam.Core.Net;
using PhoneCam.Core.Protocol;
using PhoneCam.Core.Security;

if (args.Length < 1)
{
    Console.Error.WriteLine("usage: PhoneCam.FakePhone <file.h264> [--pair <uri> | --pair-file <path>] [--host H] [--width W] [--height H] [--fps F] [--seconds S]");
    return 1;
}
string file = args[0];
string? pairUri = null, hostOverride = null;
int width = 1920, height = 1080, fps = 30, seconds = 0, rotate = 0;
bool mirror = false;
for (int i = 1; i + 1 < args.Length; i += 2)
{
    string v = args[i + 1];
    switch (args[i])
    {
        case "--rotate": rotate = int.Parse(v); break;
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

string dataDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "PhoneCam", "fakephone");
using var identity = Identity.LoadOrCreate(dataDir, "PhoneCam FakePhone");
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

var (parameterSets, accessUnits) = AnnexB.Split(File.ReadAllBytes(file));
Console.WriteLine($"{accessUnits.Count} access units, {accessUnits.Count(a => a.Keyframe)} keyframes, " +
                  $"{parameterSets.Length} bytes SPS/PPS");

using var client = new TcpClient { NoDelay = true };
client.Connect(host, port);
var ssl = new SslStream(client.GetStream());
try
{
    ssl.AuthenticateAsClient(new SslClientAuthenticationOptions
    {
        TargetHost = "phonecam",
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
channel.Send(MessageType.Hello, Messages.Hello("FakePhone"));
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
                case MessageType.Ping: channel.Send(MessageType.Pong, Messages.Pong(Messages.ParsePing(payload), MonoClock.NowUs)); break;
                case MessageType.KeyframeRequest: Interlocked.Increment(ref keyframeRequests); break;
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

channel.Send(MessageType.CodecConfig, Messages.CodecConfig(new CodecConfig(CodecConfig.H264, width, height, fps, parameterSets)));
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
    public static (byte[] ParameterSets, List<(byte[] Data, bool Keyframe)> AccessUnits) Split(byte[] stream)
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
            int type = stream[header] & 0x1F;
            var nal = stream.AsSpan(start, end - start);
            if (type is 7 or 8)
            {
                if (currentHasSlice) Flush();
                if (units.Count == 0) parameterSets.Write(nal);  // keep the first SPS/PPS
                continue;
            }
            bool isSlice = type is 1 or 5;
            // A frame may have several slices. A new frame starts at a non-slice NAL (SEI, AUD)
            // after slices, or at a slice whose first_mb_in_slice is 0 (ue(v) "1" = leading bit set).
            bool firstMbZero = isSlice && header + 1 < end && (stream[header + 1] & 0x80) != 0;
            if (currentHasSlice && (!isSlice || firstMbZero)) Flush();
            current.Write(nal);
            if (isSlice)
            {
                currentHasSlice = true;
                currentIsKey |= type == 5;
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
