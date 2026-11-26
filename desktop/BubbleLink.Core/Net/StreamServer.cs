using System.Net;
using System.Net.Security;
using System.Net.Sockets;
using System.Security.Authentication;
using System.Security.Cryptography.X509Certificates;
using BubbleLink.Core.Media;
using BubbleLink.Core.Protocol;
using BubbleLink.Core.Security;

namespace BubbleLink.Core.Net;

public sealed record StreamStats(
    int SessionId,
    string DeviceName,
    string RemoteAddress,
    int Width,
    int Height,
    string Codec,
    bool HardwareDecode,
    double Fps,
    double Mbps,
    double LatencyMs,      // capture on phone -> decoded on PC, average over the last second
    double LatencyMaxMs,
    double RttMs,
    bool ClockSynced,
    bool CameraInUse,
    long KeyframeRequests,
    FrameOrientation Orientation,
    PhoneStats? Phone,
    double DecodeMs,       // average per frame on the PC: decode + read back from the GPU
    double OutputMs);      // average per frame: rotate + hand to camera/preview

/// <summary>
/// Listens for phones (TLS, paired phones only, same network only), receives their H.264/HEVC
/// streams, decodes them and hands frames to the <see cref="FrameRouter"/>, which feeds the
/// virtual camera — one phone full screen, up to <see cref="MaxPhones"/> split screen.
/// </summary>
public sealed class StreamServer : IDisposable
{
    public const int DefaultPort = 47800;

    /// <summary>
    /// Phones streaming at once. Four keeps each tile readable at 1080p (960x540), keeps total
    /// Wi-Fi load around 30–60 Mbit/s, and four GPU decodes are cheap on any recent PC.
    /// </summary>
    public const int MaxPhones = 4;

    private const int MaxPendingConnections = 4;  // TLS handshakes / logins in progress

    private readonly TcpListener _listener;
    private readonly object _lock = new();
    private readonly List<PhoneSession> _sessions = [];
    private Thread? _acceptThread;
    private volatile bool _stopping;
    private int _nextId;

    public StreamServer(X509Certificate2 identity, PairingManager pairing, int port = DefaultPort,
        bool publishToVirtualCamera = true)
    {
        Identity = identity;
        Pairing = pairing;
        Port = port;
        _listener = new TcpListener(IPAddress.Any, port);
        Router = new FrameRouter(publishToVirtualCamera);
        Router.OutputFrame += f => FrameReady?.Invoke(f);
        int codecs = VideoDecoder.SupportedCodecs();
        Capabilities = new ServerCapabilities(codecs, 3840, 2160, 120);
    }

    public int Port { get; }
    public X509Certificate2 Identity { get; }
    public PairingManager Pairing { get; }
    public FrameRouter Router { get; }
    public ServerCapabilities Capabilities { get; }
    public string ServerName { get; set; } = Environment.MachineName;

    public event Action<int, string, string>? PhoneConnected;   // session id, device name, remote address
    public event Action<int, string>? PhoneDisconnected;        // session id, reason
    /// <summary>The picture to show (one phone, or the split screen); the buffer is reused after return.</summary>
    public event Action<Nv12Frame>? FrameReady;
    public event Action<StreamStats>? StatsUpdated;
    /// <summary>A phone reported the modes it can stream (session id, modes, index of the current one or -1).</summary>
    public event Action<int, IReadOnlyList<PhoneMode>, int>? ModesUpdated;
    public event Action<string>? Log;

    public int ConnectedPhones
    {
        get { lock (_lock) return _sessions.Count(s => s.IsAuthenticated); }
    }

    public void Start()
    {
        _listener.Start();
        _acceptThread = new Thread(AcceptLoop) { IsBackground = true, Name = "BubbleLink accept" };
        _acceptThread.Start();
        string codecs = (Capabilities.CodecMask & 1) != 0 ? "H.264" : "";
        if ((Capabilities.CodecMask & 2) != 0) codecs += codecs.Length > 0 ? " + HEVC" : "HEVC";
        Log?.Invoke($"listening on TCP {Port}, identity {Security.Identity.Fingerprint(Identity)[..16]}, " +
                    $"decoders: {codecs}, up to {MaxPhones} phones");
    }

    private void AcceptLoop()
    {
        while (!_stopping)
        {
            TcpClient client;
            try { client = _listener.AcceptTcpClient(); }
            catch (SocketException) when (_stopping) { return; }
            catch (ObjectDisposedException) { return; }

            var remote = (client.Client.RemoteEndPoint as IPEndPoint)?.Address ?? IPAddress.None;
            if (!LanPolicy.IsAllowedPeer(remote, out var reason))
            {
                Log?.Invoke($"refused {remote}: {reason}");
                client.Dispose();
                continue;
            }

            lock (_lock)
            {
                _sessions.RemoveAll(s => !s.IsAlive);
                if (_sessions.Count(s => !s.IsAuthenticated) >= MaxPendingConnections)
                {
                    Log?.Invoke($"refused {remote}: too many connections being set up");
                    client.Dispose();
                    continue;
                }
                var session = new PhoneSession(this, client, ++_nextId);
                _sessions.Add(session);
                session.Start();
            }
        }
    }

    /// <summary>
    /// A phone passed authentication. Replaces an older connection from the same phone (e.g. after
    /// a Wi-Fi hiccup); refuses when <see cref="MaxPhones"/> other phones are already streaming.
    /// </summary>
    internal bool TryRegister(PhoneSession session)
    {
        PhoneSession? stale;
        lock (_lock)
        {
            stale = _sessions.FirstOrDefault(s => s != session && s.IsAuthenticated && s.PhoneFingerprint == session.PhoneFingerprint);
            int others = _sessions.Count(s => s != session && s != stale && s.IsAuthenticated && s.IsAlive);
            if (others >= MaxPhones) return false;
            session.IsAuthenticated = true;
        }
        if (stale is not null)
        {
            Log?.Invoke($"phone \"{session.DeviceName}\" reconnected; closing its old connection");
            stale.Stop();
        }
        Router.Add(session.Id);
        return true;
    }

    internal void Unregister(PhoneSession session)
    {
        Router.Remove(session.Id);
        lock (_lock) _sessions.Remove(session);
    }

    /// <summary>Asks a phone to switch resolution / frame rate (it picks the nearest it supports).</summary>
    public void RequestMode(int sessionId, int height, int fps)
    {
        PhoneSession? session;
        lock (_lock) session = _sessions.FirstOrDefault(s => s.Id == sessionId && s.IsAuthenticated);
        session?.RequestMode(height, fps);
    }

    internal void RaiseModes(int id, IReadOnlyList<PhoneMode> modes, int current) => ModesUpdated?.Invoke(id, modes, current);
    internal void RaiseConnected(int id, string name, string remote) => PhoneConnected?.Invoke(id, name, remote);
    internal void RaiseDisconnected(int id, string reason) => PhoneDisconnected?.Invoke(id, reason);
    internal void RaiseStats(StreamStats stats) => StatsUpdated?.Invoke(stats);
    internal void RaiseLog(string message) => Log?.Invoke(message);

    public void Dispose()
    {
        _stopping = true;
        _listener.Stop();
        List<PhoneSession> sessions;
        lock (_lock) sessions = [.. _sessions];
        foreach (var s in sessions) s.Stop();
        Router.Dispose();
    }
}

internal sealed class PhoneSession
{
    private static readonly TimeSpan HandshakeTimeout = TimeSpan.FromSeconds(10);
    private const int UnauthenticatedReadTimeoutMs = 15_000;

    private readonly StreamServer _server;
    private readonly TcpClient _client;
    private readonly ClockSync _clock = new();
    private readonly Thread _thread;
    private MessageChannel? _channel;
    private Timer? _pingTimer;
    private volatile bool _stopped;

    private readonly string _remote;
    private bool _announced;
    private CodecConfig? _config;
    private VideoDecoder? _decoder;
    private bool _needKeyframe = true;
    private long _lastKeyframeRequestUs;
    private long _keyframeRequests;

    // per-second stats
    private long _statsStartUs;
    private int _frames;
    private long _bytes;
    private double _latencySumMs;
    private double _latencyMaxMs;
    private int _latencyCount;
    private int _width, _height;
    private FrameOrientation _orientation;
    private PhoneStats? _phoneStats;
    private Nv12Frame _frame = new();
    private Nv12Frame _transformed = new();
    private long _decodeUs, _outputUs;

    // Decoder placement: start on the CPU (fastest for <=1080p and no added frame of delay) and
    // move to the GPU, which reads frames back pipelined (+1 frame of delay, far more throughput),
    // when the CPU needs most of the frame interval - e.g. 4K60. BUBBLELINK_DECODER=cpu|gpu pins it.
    private static readonly string? ForcedDecoder = Environment.GetEnvironmentVariable("BUBBLELINK_DECODER")?.ToLowerInvariant();
    private bool _useGpu = ForcedDecoder == "gpu";
    private bool _decoderSwitched = ForcedDecoder is "cpu" or "gpu";
    private bool _decoderFinal = ForcedDecoder is "cpu" or "gpu";
    private int _slowSeconds;
    private double _msBeforeSwitch;
    private int _secondsSinceSwitch;

    public PhoneSession(StreamServer server, TcpClient client, int id)
    {
        _server = server;
        _client = client;
        Id = id;
        _remote = client.Client.RemoteEndPoint?.ToString() ?? "?";
        _thread = new Thread(Run) { IsBackground = true, Name = $"BubbleLink session {id}" };
    }

    public int Id { get; }
    public string DeviceName { get; private set; } = "?";
    public string PhoneFingerprint { get; private set; } = "";
    public volatile bool IsAuthenticated;
    public bool IsAlive => (_thread.ThreadState & ThreadState.Stopped) == 0;  // not started yet counts as alive

    public void Start() => _thread.Start();

    public void Stop()
    {
        _stopped = true;
        _client.Dispose();
    }

    private void Run()
    {
        string reason = "connection closed";
        try
        {
            _client.NoDelay = true;
            var ssl = new SslStream(_client.GetStream(), leaveInnerStreamOpen: false);
            var options = new SslServerAuthenticationOptions
            {
                ServerCertificate = _server.Identity,
                ClientCertificateRequired = true,
                // Trust comes from pinned fingerprints (checked below), not from CAs or names.
                RemoteCertificateValidationCallback = (_, cert, _, _) => cert is not null,
                EnabledSslProtocols = SslProtocols.Tls12 | SslProtocols.Tls13,
                CertificateRevocationCheckMode = X509RevocationMode.NoCheck,
            };
            using (var cts = new CancellationTokenSource(HandshakeTimeout))
                ssl.AuthenticateAsServerAsync(options, cts.Token).GetAwaiter().GetResult();
            PhoneFingerprint = Identity.Fingerprint(ssl.RemoteCertificate!);
            ssl.ReadTimeout = UnauthenticatedReadTimeoutMs;
            _channel = new MessageChannel(ssl);
            _server.RaiseLog($"[{Id}] TLS {ssl.SslProtocol} from {_remote}, phone id {PhoneFingerprint[..16]}");

            _statsStartUs = MonoClock.NowUs;

            while (!_stopped && _channel.TryRead(out var type, out var payload))
            {
                if (!IsAuthenticated && type is not (MessageType.Hello or MessageType.Pair or MessageType.Pong))
                    throw new InvalidDataException($"{type} before authentication");

                switch (type)
                {
                    case MessageType.Hello:
                        var (version, name) = Messages.ParseHello(payload);
                        DeviceName = name;
                        _channel.Send(MessageType.Hello, Messages.Hello(_server.ServerName));
                        if (version < Messages.ProtocolVersion)
                        {
                            Reject(AuthCode.UnsupportedVersion);
                            throw new InvalidDataException($"phone uses protocol v{version}");
                        }
                        if (_server.Pairing.IsPaired(PhoneFingerprint)) Accept(ssl);
                        // otherwise wait for PAIR (bounded by the read timeout)
                        break;

                    case MessageType.Pair:
                        if (IsAuthenticated) break;
                        if (!_server.Pairing.TryPair(Messages.ParsePair(payload), PhoneFingerprint, DeviceName))
                        {
                            Reject(AuthCode.BadPairingCode);
                            throw new InvalidDataException("wrong or expired pairing code");
                        }
                        _server.RaiseLog($"[{Id}] paired \"{DeviceName}\"");
                        Accept(ssl);
                        break;

                    case MessageType.CodecConfig:
                        OnCodecConfig(Messages.ParseCodecConfig(payload));
                        break;

                    case MessageType.Video:
                        _bytes += payload.Length;
                        HandleVideo(payload);
                        break;

                    case MessageType.Orientation:
                        var orientation = Messages.ParseOrientation(payload);
                        if (orientation != _orientation)
                            _server.RaiseLog($"[{Id}] orientation: rotate {orientation.RotationDegrees}°{(orientation.Mirror ? ", mirrored" : "")}");
                        _orientation = orientation;
                        break;

                    case MessageType.Stats:
                        _phoneStats = Messages.ParseStats(payload);
                        break;

                    case MessageType.Modes:
                        var (modes, current) = Messages.ParseModes(payload);
                        _server.RaiseModes(Id, modes, current);
                        break;

                    case MessageType.Ping:
                        _channel.Send(MessageType.Pong, Messages.Pong(Messages.ParsePing(payload), MonoClock.NowUs));
                        break;

                    case MessageType.Pong:
                        var (echoed, responder) = Messages.ParsePong(payload);
                        _clock.AddSample(echoed, responder, MonoClock.NowUs);
                        break;
                }
                if (IsAuthenticated) MaybeReportStats();
            }
            if (!IsAuthenticated) reason = "phone is not paired";
        }
        catch (IOException) when (!IsAuthenticated && !_stopped)
        {
            reason = "phone is not paired (no valid pairing code)";
        }
        catch (Exception ex) when (ex is IOException or SocketException or InvalidDataException or ObjectDisposedException
                                       or AuthenticationException or OperationCanceledException)
        {
            reason = _stopped ? "replaced or stopped" : ex.Message;
        }
        catch (Exception ex)
        {
            reason = "error: " + ex.Message;
            _server.RaiseLog(ex.ToString());
        }
        finally
        {
            _pingTimer?.Dispose();
            _client.Dispose();
            _decoder?.Dispose();  // created on this thread, disposed on it too
            _server.Unregister(this);
            _server.RaiseLog($"[{Id}] disconnected {_remote} ({reason})");
            if (_announced) _server.RaiseDisconnected(Id, reason);
        }
    }

    private void Accept(SslStream ssl)
    {
        if (!_server.TryRegister(this))
        {
            Reject(AuthCode.ServerFull);
            throw new InvalidDataException($"already {StreamServer.MaxPhones} phones connected");
        }
        ssl.ReadTimeout = Timeout.Infinite;
        _channel!.Send(MessageType.AuthResult, Messages.AuthResult(AuthCode.Accepted, _server.ServerName));
        _channel.Send(MessageType.Capabilities, Messages.Capabilities(_server.Capabilities));
        _pingTimer = new Timer(_ => SendPing(), null, 0, 1000);
        _announced = true;
        _server.RaiseConnected(Id, DeviceName, _remote);
    }

    public void RequestMode(int height, int fps)
    {
        try { _channel?.Send(MessageType.SetMode, Messages.SetMode(height, fps)); }
        catch (Exception) { /* the read loop reports the disconnect */ }
        _server.RaiseLog($"[{Id}] asked phone for {height}p {fps} fps");
    }

    private void Reject(AuthCode code)
    {
        try { _channel?.Send(MessageType.AuthResult, Messages.AuthResult(code, _server.ServerName)); }
        catch (IOException) { }
    }

    private void OnCodecConfig(CodecConfig config)
    {
        if (config.Codec is not (CodecConfig.H264 or CodecConfig.Hevc))
            throw new InvalidDataException($"unsupported codec {config.Codec}");
        bool reuse = _decoder is not null && _config is not null && _config.Codec == config.Codec &&
                     _config.Width == config.Width && _config.Height == config.Height && _config.Fps == config.Fps;
        _config = config;
        _needKeyframe = true;
        if (reuse)
        {
            _decoder!.Flush();
            return;
        }
        if (ForcedDecoder is not ("cpu" or "gpu"))
        {
            _useGpu = false;  // a new stream gets to try the CPU first again
            _decoderSwitched = false;
            _decoderFinal = false;
        }
        _slowSeconds = 0;
        CreateDecoder();
    }

    private void CreateDecoder()
    {
        var config = _config!;
        _decoder?.Dispose();
        _decoder = null;
        _decoder = new VideoDecoder(config.Codec, config.Width, config.Height, _useGpu);
        _server.RaiseLog($"[{Id}] stream {config.CodecName} {config.Width}x{config.Height} @ {config.Fps} fps " +
                         $"({(_decoder.IsHardware ? "GPU decode on " + _decoder.Adapter : "CPU decode")})");
    }

    /// <summary>
    /// Once per second. If the stream falls behind because decoding is too slow, try the other
    /// decoder (CPU <-> GPU); if that turns out slower still, go back. At most one round trip.
    /// </summary>
    private void CheckDecoderSpeed(double decodeMsPerFrame, double fps)
    {
        if (_decoderFinal || _config is null || _frames == 0) return;
        double budgetMs = 1000.0 / Math.Max(1, _config.Fps);

        if (_decoderSwitched)
        {
            if (++_secondsSinceSwitch < 3) return;  // let the new decoder settle first
            _decoderFinal = true;
            if (decodeMsPerFrame <= _msBeforeSwitch) return;
            _useGpu = !_useGpu;
            _server.RaiseLog($"[{Id}] {(_useGpu ? "CPU" : "GPU")} decoding is slower ({decodeMsPerFrame:0.0} vs " +
                             $"{_msBeforeSwitch:0.0} ms per frame); going back to {(_useGpu ? "GPU" : "CPU")}");
        }
        else
        {
            // Over 75% of the frame interval leaves too little headroom: latency starts to build.
            bool fallingBehind = decodeMsPerFrame > 0.75 * budgetMs;
            _slowSeconds = fallingBehind ? _slowSeconds + 1 : 0;
            if (_slowSeconds < 2) return;
            _decoderSwitched = true;
            _secondsSinceSwitch = 0;
            _msBeforeSwitch = decodeMsPerFrame;
            _useGpu = !_useGpu;
            _server.RaiseLog($"[{Id}] {(_useGpu ? "CPU" : "GPU")} decoding can't keep up ({decodeMsPerFrame:0.0} ms per " +
                             $"frame, {fps:0} of {_config.Fps} fps); trying {(_useGpu ? "GPU" : "CPU")}");
        }
        CreateDecoder();
        _needKeyframe = true;
        RequestKeyframe();
    }

    private void HandleVideo(byte[] payload)
    {
        var (captureUs, keyframe) = Messages.ParseVideoHeader(payload);
        var data = payload.AsSpan(Messages.VideoHeaderSize);
        var decoder = _decoder;

        if (_config is null || decoder is null || (_needKeyframe && !keyframe))
        {
            RequestKeyframe();
            return;
        }

        long t0 = MonoClock.NowUs;
        int hr;
        if (keyframe)
        {
            // Prepend parameter sets so the decoder can always start (or restart) at a keyframe.
            var au = new byte[_config.ParameterSets.Length + data.Length];
            _config.ParameterSets.CopyTo(au, 0);
            data.CopyTo(au.AsSpan(_config.ParameterSets.Length));
            hr = decoder.Decode(au, captureUs);
            _needKeyframe = false;
        }
        else
        {
            hr = decoder.Decode(data, captureUs);
        }

        if (hr < 0)
        {
            _server.RaiseLog($"[{Id}] decode error 0x{hr:X8}, waiting for keyframe");
            decoder.Flush();
            _needKeyframe = true;
            RequestKeyframe();
            return;
        }

        long t1 = MonoClock.NowUs;
        _decodeUs += t1 - t0;
        while (decoder.TryGetFrame(_frame))
        {
            long t2 = MonoClock.NowUs;
            _frames++;
            if (_clock.HasEstimate)
            {
                double latencyMs = (MonoClock.NowUs - _clock.ToPcTime(_frame.CaptureTimeUs)) / 1000.0;
                _latencySumMs += latencyMs;
                _latencyMaxMs = Math.Max(_latencyMaxMs, latencyMs);
                _latencyCount++;
            }
            // Hand the frame to the router's output thread (buffers are swapped, not copied).
            if (_orientation.IsIdentity)
            {
                _width = _frame.Width;
                _height = _frame.Height;
                _server.Router.Submit(Id, ref _frame);
            }
            else
            {
                ColorConvert.Transform(_frame, _orientation.RotationDegrees, _orientation.Mirror, _transformed);
                _width = _transformed.Width;
                _height = _transformed.Height;
                _server.Router.Submit(Id, ref _transformed);
            }
            _outputUs += MonoClock.NowUs - t2;
        }
    }

    private void RequestKeyframe()
    {
        long now = MonoClock.NowUs;
        if (now - _lastKeyframeRequestUs < 500_000) return;  // at most twice a second
        _lastKeyframeRequestUs = now;
        _keyframeRequests++;
        _channel?.Send(MessageType.KeyframeRequest, ReadOnlySpan<byte>.Empty);
    }

    private void SendPing()
    {
        try { _channel?.Send(MessageType.Ping, Messages.Ping(MonoClock.NowUs)); }
        catch (Exception) { /* the read loop reports the disconnect */ }
    }

    private void MaybeReportStats()
    {
        long now = MonoClock.NowUs;
        long elapsed = now - _statsStartUs;
        if (elapsed < 1_000_000) return;
        double secs = elapsed / 1e6;
        _decoder?.TakeTiming();  // reset the native counters (detail kept for debugging)
        double decodeMs = _frames > 0 ? _decodeUs / 1000.0 / _frames : 0;
        _server.RaiseStats(new StreamStats(
            Id, DeviceName, _remote, _width, _height,
            _config?.CodecName ?? "-",
            _decoder?.IsHardware ?? false,
            _frames / secs,
            _bytes * 8 / secs / 1e6,
            _latencyCount > 0 ? _latencySumMs / _latencyCount : double.NaN,
            _latencyCount > 0 ? _latencyMaxMs : double.NaN,
            _clock.RttUs / 1000.0,
            _clock.HasEstimate,
            _server.Router.CameraInUse,
            _keyframeRequests,
            _orientation,
            _phoneStats,
            decodeMs,
            _frames > 0 ? _outputUs / 1000.0 / _frames : 0));
        CheckDecoderSpeed(decodeMs, _frames / secs);
        _decodeUs = 0;
        _outputUs = 0;
        _statsStartUs = now;
        _frames = 0;
        _bytes = 0;
        _latencySumMs = 0;
        _latencyMaxMs = 0;
        _latencyCount = 0;
    }
}
