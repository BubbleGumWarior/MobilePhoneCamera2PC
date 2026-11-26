using System.Net;
using System.Net.Security;
using System.Net.Sockets;
using System.Security.Authentication;
using System.Security.Cryptography.X509Certificates;
using PhoneCam.Core.Media;
using PhoneCam.Core.Protocol;
using PhoneCam.Core.Security;

namespace PhoneCam.Core.Net;

public sealed record StreamStats(
    string DeviceName,
    string RemoteAddress,
    int Width,
    int Height,
    double Fps,
    double Mbps,
    double LatencyMs,      // capture on phone -> decoded on PC, average over the last second
    double LatencyMaxMs,
    double RttMs,
    bool ClockSynced,
    bool CameraInUse,
    long KeyframeRequests,
    FrameOrientation Orientation,
    PhoneStats? Phone);

/// <summary>
/// Listens for the phone (TLS, paired phones only, same network only), receives its H.264
/// stream, decodes it and feeds the virtual camera. One phone at a time.
/// </summary>
public sealed class StreamServer : IDisposable
{
    public const int DefaultPort = 47800;

    private readonly TcpListener _listener;
    private readonly object _lock = new();
    private Thread? _acceptThread;
    private PhoneSession? _session;
    private volatile bool _stopping;

    public StreamServer(X509Certificate2 identity, PairingManager pairing, int port = DefaultPort)
    {
        Identity = identity;
        Pairing = pairing;
        Port = port;
        _listener = new TcpListener(IPAddress.Any, port);
    }

    public int Port { get; }
    public X509Certificate2 Identity { get; }
    public PairingManager Pairing { get; }
    public bool PublishToVirtualCamera { get; set; } = true;
    public string ServerName { get; set; } = Environment.MachineName;

    public event Action<string, string>? PhoneConnected;   // device name, remote address
    public event Action<string>? PhoneDisconnected;        // reason
    /// <summary>Raised on the session thread for every decoded frame; the frame is reused after return.</summary>
    public event Action<Nv12Frame>? FrameDecoded;
    public event Action<StreamStats>? StatsUpdated;
    public event Action<string>? Log;

    public void Start()
    {
        _listener.Start();
        _acceptThread = new Thread(AcceptLoop) { IsBackground = true, Name = "PhoneCam accept" };
        _acceptThread.Start();
        Log?.Invoke($"listening on TCP {Port}, identity {Security.Identity.Fingerprint(Identity)[..16]}");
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
                if (_session is { IsAlive: true })
                {
                    Log?.Invoke($"refused {remote}: a phone is already connected");
                    client.Dispose();
                    continue;
                }
                _session = new PhoneSession(this, client);
                _session.Start();
            }
        }
    }

    internal void RaiseConnected(string name, string remote) => PhoneConnected?.Invoke(name, remote);
    internal void RaiseDisconnected(string reason) => PhoneDisconnected?.Invoke(reason);
    internal void RaiseFrame(Nv12Frame frame) => FrameDecoded?.Invoke(frame);
    internal void RaiseStats(StreamStats stats) => StatsUpdated?.Invoke(stats);
    internal void RaiseLog(string message) => Log?.Invoke(message);

    public void Dispose()
    {
        _stopping = true;
        _listener.Stop();
        PhoneSession? session;
        lock (_lock) session = _session;
        session?.Stop();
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

    private string _deviceName = "?";
    private readonly string _remote;
    private bool _authenticated;
    private bool _announced;
    private CodecConfig? _config;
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
    private bool _cameraInUse;
    private int _width, _height;
    private FrameOrientation _orientation;
    private PhoneStats? _phoneStats;
    private readonly Nv12Frame _transformed = new();

    public PhoneSession(StreamServer server, TcpClient client)
    {
        _server = server;
        _client = client;
        _remote = client.Client.RemoteEndPoint?.ToString() ?? "?";
        _thread = new Thread(Run) { IsBackground = true, Name = "PhoneCam session" };
    }

    public bool IsAlive => _thread.IsAlive;

    public void Start() => _thread.Start();

    public void Stop()
    {
        _stopped = true;
        _client.Dispose();
    }

    private void Run()
    {
        string reason = "connection closed";
        H264Decoder? decoder = null;
        VirtualCameraFeed? camera = null;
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
            string phoneFingerprint = Identity.Fingerprint(ssl.RemoteCertificate!);
            ssl.ReadTimeout = UnauthenticatedReadTimeoutMs;
            _channel = new MessageChannel(ssl);
            _server.RaiseLog($"TLS {ssl.SslProtocol} from {_remote}, phone id {phoneFingerprint[..16]}");

            decoder = new H264Decoder();  // created on this thread (COM apartment), disposed here too
            if (_server.PublishToVirtualCamera) camera = new VirtualCameraFeed();
            var frame = new Nv12Frame();
            _statsStartUs = MonoClock.NowUs;

            while (!_stopped && _channel.TryRead(out var type, out var payload))
            {
                if (!_authenticated && type is not (MessageType.Hello or MessageType.Pair or MessageType.Pong))
                    throw new InvalidDataException($"{type} before authentication");

                switch (type)
                {
                    case MessageType.Hello:
                        var (version, name) = Messages.ParseHello(payload);
                        _deviceName = name;
                        _channel.Send(MessageType.Hello, Messages.Hello(_server.ServerName));
                        if (version < Messages.ProtocolVersion)
                        {
                            Reject(AuthCode.UnsupportedVersion);
                            throw new InvalidDataException($"phone uses protocol v{version}");
                        }
                        if (_server.Pairing.IsPaired(phoneFingerprint)) Accept(ssl);
                        // otherwise wait for PAIR (bounded by the read timeout)
                        break;

                    case MessageType.Pair:
                        if (_authenticated) break;
                        if (!_server.Pairing.TryPair(Messages.ParsePair(payload), phoneFingerprint, _deviceName))
                        {
                            Reject(AuthCode.BadPairingCode);
                            throw new InvalidDataException("wrong or expired pairing code");
                        }
                        _server.RaiseLog($"paired \"{_deviceName}\"");
                        Accept(ssl);
                        break;

                    case MessageType.CodecConfig:
                        _config = Messages.ParseCodecConfig(payload);
                        if (_config.Codec != CodecConfig.H264) throw new InvalidDataException($"unsupported codec {_config.Codec}");
                        decoder.Flush();
                        _needKeyframe = true;
                        _server.RaiseLog($"stream config {_config.Width}x{_config.Height} @ {_config.Fps} fps");
                        break;

                    case MessageType.Video:
                        _bytes += payload.Length;
                        HandleVideo(payload, decoder, camera, frame);
                        break;

                    case MessageType.Orientation:
                        var orientation = Messages.ParseOrientation(payload);
                        if (orientation != _orientation)
                            _server.RaiseLog($"orientation: rotate {orientation.RotationDegrees}°{(orientation.Mirror ? ", mirrored" : "")}");
                        _orientation = orientation;
                        break;

                    case MessageType.Stats:
                        _phoneStats = Messages.ParseStats(payload);
                        break;

                    case MessageType.Ping:
                        _channel.Send(MessageType.Pong, Messages.Pong(Messages.ParsePing(payload), MonoClock.NowUs));
                        break;

                    case MessageType.Pong:
                        var (echoed, responder) = Messages.ParsePong(payload);
                        _clock.AddSample(echoed, responder, MonoClock.NowUs);
                        break;
                }
                if (_authenticated) MaybeReportStats();
            }
            if (!_authenticated) reason = "phone is not paired";
        }
        catch (IOException) when (!_authenticated)
        {
            reason = "phone is not paired (no valid pairing code)";
        }
        catch (Exception ex) when (ex is IOException or SocketException or InvalidDataException or ObjectDisposedException
                                       or AuthenticationException or OperationCanceledException)
        {
            reason = ex.Message;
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
            camera?.Dispose();
            decoder?.Dispose();
            _server.RaiseLog($"disconnected {_remote} ({reason})");
            if (_announced) _server.RaiseDisconnected(reason);
        }
    }

    private void Accept(SslStream ssl)
    {
        _authenticated = true;
        ssl.ReadTimeout = Timeout.Infinite;
        _channel!.Send(MessageType.AuthResult, Messages.AuthResult(AuthCode.Accepted, _server.ServerName));
        _pingTimer = new Timer(_ => SendPing(), null, 0, 1000);
        _announced = true;
        _server.RaiseConnected(_deviceName, _remote);
    }

    private void Reject(AuthCode code)
    {
        try { _channel?.Send(MessageType.AuthResult, Messages.AuthResult(code, _server.ServerName)); }
        catch (IOException) { }
    }

    private void HandleVideo(byte[] payload, H264Decoder decoder, VirtualCameraFeed? camera, Nv12Frame frame)
    {
        var (captureUs, keyframe) = Messages.ParseVideoHeader(payload);
        var data = payload.AsSpan(Messages.VideoHeaderSize);

        if (_config is null || (_needKeyframe && !keyframe))
        {
            RequestKeyframe();
            return;
        }

        int hr;
        if (keyframe)
        {
            // Prepend SPS/PPS so the decoder can always start (or restart) at a keyframe.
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
            _server.RaiseLog($"decode error 0x{hr:X8}, waiting for keyframe");
            decoder.Flush();
            _needKeyframe = true;
            RequestKeyframe();
            return;
        }

        while (decoder.TryGetFrame(frame))
        {
            var output = frame;
            if (!_orientation.IsIdentity)
            {
                ColorConvert.Transform(frame, _orientation.RotationDegrees, _orientation.Mirror, _transformed);
                output = _transformed;
            }
            _frames++;
            _width = output.Width;
            _height = output.Height;
            if (_clock.HasEstimate)
            {
                double latencyMs = (MonoClock.NowUs - _clock.ToPcTime(frame.CaptureTimeUs)) / 1000.0;
                _latencySumMs += latencyMs;
                _latencyMaxMs = Math.Max(_latencyMaxMs, latencyMs);
                _latencyCount++;
            }
            if (camera is not null) _cameraInUse = camera.Publish(output);
            _server.RaiseFrame(output);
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
        _server.RaiseStats(new StreamStats(
            _deviceName, _remote, _width, _height,
            _frames / secs,
            _bytes * 8 / secs / 1e6,
            _latencyCount > 0 ? _latencySumMs / _latencyCount : double.NaN,
            _latencyCount > 0 ? _latencyMaxMs : double.NaN,
            _clock.RttUs / 1000.0,
            _clock.HasEstimate,
            _cameraInUse,
            _keyframeRequests,
            _orientation,
            _phoneStats));
        _statsStartUs = now;
        _frames = 0;
        _bytes = 0;
        _latencySumMs = 0;
        _latencyMaxMs = 0;
        _latencyCount = 0;
    }
}
