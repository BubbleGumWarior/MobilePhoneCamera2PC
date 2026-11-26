using System.IO;
using System.Net.Sockets;
using System.Security.Cryptography.X509Certificates;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using PhoneCam.Core.Media;
using PhoneCam.Core.Net;
using PhoneCam.Core.Security;
using QRCoder;

namespace PhoneCam.Desktop;

public partial class MainWindow : Window
{
    private static readonly string DataDir =
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "PhoneCam");

    private readonly X509Certificate2 _identity;
    private readonly string _fingerprint;
    private readonly PairingManager _pairing;
    private readonly StreamServer _server;
    private ServiceAdvertiser? _advertiser;
    private VirtualCameraDevice? _camera;
    private readonly DispatcherTimer _pairingTimer = new() { Interval = TimeSpan.FromSeconds(15) };
    private string? _shownCode;

    // Latest converted frame, written on the network thread, drawn on the UI thread.
    private readonly object _frameLock = new();
    private byte[] _bgra = [];
    private int _frameWidth, _frameHeight;
    private int _renderQueued;
    private WriteableBitmap? _bitmap;

    public MainWindow()
    {
        InitializeComponent();

        _identity = Identity.LoadOrCreate(DataDir, $"PhoneCam {Environment.MachineName}");
        _fingerprint = Identity.Fingerprint(_identity);
        _pairing = new PairingManager(DataDir);
        _server = new StreamServer(_identity, _pairing);

        _pairing.DevicePaired += d => Dispatcher.BeginInvoke(() =>
        {
            AppLog.Write($"paired {d.Name} ({d.Fingerprint[..16]})");
            RefreshPairing(force: true);
        });
        _pairingTimer.Tick += (_, _) => RefreshPairing(force: false);
        _pairingTimer.Start();
        RefreshPairing(force: true);

        _server.FrameDecoded += OnFrame;
        _server.StatsUpdated += s =>
        {
            AppLog.Write($"stats {s.Width}x{s.Height} fps={s.Fps:0.0} mbps={s.Mbps:0.00} latency={s.LatencyMs:0.0}ms " +
                         $"max={s.LatencyMaxMs:0.0}ms rtt={s.RttMs:0.0}ms camera={(s.CameraInUse ? "in-use" : "idle")} " +
                         $"kfreq={s.KeyframeRequests} rot={s.Orientation.RotationDegrees}{(s.Orientation.Mirror ? "m" : "")}" +
                         (s.Phone is { } p
                             ? $" phone: enc={p.EncoderLatencyMs}ms temp={p.BatteryTempC:0.0}C batt={p.BatteryPercent}% " +
                               $"thermal={p.ThermalText} target={p.BitrateBps / 1e6:0.0}mbps dropped={p.DroppedFrames}"
                             : ""));
            Dispatcher.BeginInvoke(() => ShowStats(s));
        };
        _server.PhoneConnected += (name, remote) => Dispatcher.BeginInvoke(() => StatsText.Text = $"connected: {name} ({remote})");
        _server.PhoneDisconnected += reason => Dispatcher.BeginInvoke(() =>
        {
            StatsText.Text = $"disconnected: {reason}";
            WaitingPanel.Visibility = Visibility.Visible;
            Preview.Source = null;
            _bitmap = null;
            RefreshPairing(force: true);
        });
        _server.Log += AppLog.Write;

        try
        {
            _server.Start();
            StatsText.Text = $"listening on port {_server.Port}";
        }
        catch (SocketException ex)
        {
            StatsText.Text = $"cannot listen on port {_server.Port}: {ex.Message}";
        }

        var (advertiser, hr) = ServiceAdvertiser.Start(_server.ServerName, _server.Port, Identity.ServerId(_fingerprint));
        _advertiser = advertiser;
        AppLog.Write(advertiser is null ? $"mDNS registration failed 0x{hr:X8}" : "mDNS: advertising _phonecam._tcp");

        Loaded += async (_, _) =>
        {
            var (camera, error) = await VirtualCameraDevice.CreateAsync();
            _camera = camera;
            CameraText.Text = error ?? "Virtual camera \"PhoneCam\" is ready — pick it in Discord, Zoom, Teams, OBS…";
            AppLog.Write(error ?? "virtual camera created");
        };
        Closed += (_, _) =>
        {
            _server.Dispose();
            _advertiser?.Dispose();
            _camera?.Dispose();
        };
    }

    /// <summary>Redraws the pairing QR code when the one-time code changed (used or expired).</summary>
    private void RefreshPairing(bool force)
    {
        var (code, expires) = _pairing.CurrentCode;
        int minutes = Math.Max(1, (int)Math.Ceiling((expires - DateTimeOffset.UtcNow).TotalMinutes));
        CodeExpiryText.Text = $"The code changes every {PairingManager.CodeLifetime.TotalMinutes:0} minutes (next in {minutes} min).";

        var devices = _pairing.Devices;
        PairedText.Text = devices.Count == 0
            ? "No phones paired yet."
            : "Paired: " + string.Join(", ", devices.Select(d => d.Name));

        if (!force && code == _shownCode) return;
        _shownCode = code;
        var hosts = LanPolicy.AdvertisedAddresses().Select(a => a.ToString());
        string uri = PairingManager.BuildPairingUri(_server.ServerName, Identity.ServerId(_fingerprint), _fingerprint,
            hosts, _server.Port, code);

        using var data = QRCodeGenerator.GenerateQrCode(uri, QRCodeGenerator.ECCLevel.M);
        var png = new PngByteQRCode(data).GetGraphic(8, [0, 0, 0], [255, 255, 255], drawQuietZones: false);
        var image = new BitmapImage();
        image.BeginInit();
        image.StreamSource = new MemoryStream(png);
        image.CacheOption = BitmapCacheOption.OnLoad;
        image.EndInit();
        image.Freeze();
        PairingQr.Source = image;

        // Development aid: lets PhoneCam.FakePhone pair without a camera. Off unless the variable is set.
        var devFile = Environment.GetEnvironmentVariable("PHONECAM_DEV_PAIRING_FILE");
        if (!string.IsNullOrEmpty(devFile)) File.WriteAllText(devFile, uri);
    }

    private void OnFrame(Nv12Frame frame)
    {
        lock (_frameLock)
        {
            ColorConvert.Nv12ToBgra(frame, ref _bgra);
            _frameWidth = frame.Width;
            _frameHeight = frame.Height;
        }
        // Only one pending render at a time: if the UI is behind, it just draws the newest frame.
        if (Interlocked.Exchange(ref _renderQueued, 1) == 0)
            Dispatcher.BeginInvoke(Render, DispatcherPriority.Render);
    }

    private void Render()
    {
        Interlocked.Exchange(ref _renderQueued, 0);
        lock (_frameLock)
        {
            if (_frameWidth == 0) return;
            if (_bitmap is null || _bitmap.PixelWidth != _frameWidth || _bitmap.PixelHeight != _frameHeight)
            {
                _bitmap = new WriteableBitmap(_frameWidth, _frameHeight, 96, 96, PixelFormats.Bgra32, null);
                Preview.Source = _bitmap;
            }
            _bitmap.WritePixels(new Int32Rect(0, 0, _frameWidth, _frameHeight), _bgra, _frameWidth * 4, 0);
        }
        WaitingPanel.Visibility = Visibility.Collapsed;
    }

    private void ShowStats(StreamStats s)
    {
        string latency = s.ClockSynced && !double.IsNaN(s.LatencyMs)
            ? $"{s.LatencyMs:0} ms (max {s.LatencyMaxMs:0})"
            : "syncing clock…";
        string phone = s.Phone is { } p
            ? $"phone: encode {p.EncoderLatencyMs} ms   battery {p.BatteryPercent}% {p.BatteryTempC:0.0} °C   " +
              $"thermal {p.ThermalText}   dropped {p.DroppedFrames}"
            : "phone: (no stats)";
        StatsText.Text =
            $"{s.DeviceName}  {s.RemoteAddress}  (encrypted)\n" +
            $"{s.Width}x{s.Height}  {s.Fps:0.0} fps  {s.Mbps:0.0} Mbit/s" +
            (s.Phone is { } q ? $" (target {q.BitrateBps / 1e6:0.0})" : "") + "\n" +
            $"capture→decoded {latency}   rtt {s.RttMs:0.0} ms\n" +
            phone + "\n" +
            $"virtual camera: {(s.CameraInUse ? "in use" : "idle")}   keyframe requests {s.KeyframeRequests}";
    }
}
