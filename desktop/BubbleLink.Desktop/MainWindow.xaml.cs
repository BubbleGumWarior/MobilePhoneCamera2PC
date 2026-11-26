using System.IO;
using System.Net.Sockets;
using System.Security.Cryptography.X509Certificates;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using BubbleLink.Core.Media;
using BubbleLink.Core.Net;
using BubbleLink.Core.Security;
using QRCoder;

namespace BubbleLink.Desktop;

public partial class MainWindow : Window
{
    private static readonly string DataDir =
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "BubbleLink");

    private readonly X509Certificate2 _identity;
    private readonly string _fingerprint;
    private readonly PairingManager _pairing;
    private readonly StreamServer _server;
    private ServiceAdvertiser? _advertiser;
    private VirtualCameraDevice? _camera;
    private readonly DispatcherTimer _pairingTimer = new() { Interval = TimeSpan.FromSeconds(15) };
    private string? _shownCode;

    // Latest converted frame, written on the network thread, drawn on the UI thread.
    private const int PreviewMaxFps = 60;
    private readonly object _frameLock = new();
    private byte[] _bgra = [];
    private int _frameWidth, _frameHeight;
    private int _renderQueued;
    private long _lastPreviewUs;
    private WriteableBitmap? _bitmap;

    // Per-phone stats, keyed by session id (UI thread only).
    private readonly SortedDictionary<int, StreamStats> _stats = new();
    private readonly Dictionary<int, string> _names = new();
    private readonly Dictionary<int, ComboBox> _modeBoxes = new();
    private bool _updatingModes;
    private bool _pairingOverlay;

    /// <summary>Short status for the tray icon tooltip.</summary>
    public event Action<string>? StatusChanged;

    public MainWindow()
    {
        InitializeComponent();

        _identity = Identity.LoadOrCreate(DataDir, $"BubbleLink {Environment.MachineName}");
        _fingerprint = Identity.Fingerprint(_identity);
        _pairing = new PairingManager(DataDir);
        _server = new StreamServer(_identity, _pairing);

        _pairing.DevicePaired += d => Dispatcher.BeginInvoke(() =>
        {
            AppLog.Write($"paired {d.Name} ({d.Fingerprint[..16]})");
            RefreshPairing(force: true);
        });
        _pairingTimer.Tick += (_, _) =>
        {
            RefreshPairing(force: false);
            CheckNetworkCategory();
        };
        CheckNetworkCategory();
        _pairingTimer.Start();
        RefreshPairing(force: true);

        _server.FrameReady += OnFrame;
        _server.StatsUpdated += s =>
        {
            AppLog.Write($"stats [{s.SessionId}] {s.Codec} {(s.HardwareDecode ? "gpu" : "cpu")} " +
                         $"dec={s.DecodeMs:0.0}ms out={s.OutputMs:0.0}ms " +
                         $"{s.Width}x{s.Height} fps={s.Fps:0.0} mbps={s.Mbps:0.00} latency={s.LatencyMs:0.0}ms " +
                         $"max={s.LatencyMaxMs:0.0}ms rtt={s.RttMs:0.0}ms camera={(s.CameraInUse ? "in-use" : "idle")} " +
                         $"kfreq={s.KeyframeRequests} rot={s.Orientation.RotationDegrees}{(s.Orientation.Mirror ? "m" : "")}" +
                         (s.Phone is { } p
                             ? $" phone: enc={p.EncoderLatencyMs}ms temp={p.BatteryTempC:0.0}C batt={p.BatteryPercent}% " +
                               $"thermal={p.ThermalText} target={p.BitrateBps / 1e6:0.0}mbps dropped={p.DroppedFrames}"
                             : ""));
            Dispatcher.BeginInvoke(() =>
            {
                if (!_names.ContainsKey(s.SessionId)) return;  // already disconnected
                _stats[s.SessionId] = s;
                ShowStats();
            });
        };
        _server.PhoneConnected += (id, name, remote) => Dispatcher.BeginInvoke(() =>
        {
            _names[id] = name;
            _pairingOverlay = false;
            UpdatePhoneState();
        });
        _server.ModesUpdated += (id, modes, current) => Dispatcher.BeginInvoke(() => ShowModes(id, modes, current));
        _server.PhoneDisconnected += (id, reason) => Dispatcher.BeginInvoke(() =>
        {
            string name = _names.GetValueOrDefault(id, "phone");
            _names.Remove(id);
            _stats.Remove(id);
            RemoveModeRow(id);
            AppLog.Write($"{name} left: {reason}");
            UpdatePhoneState(lastEvent: $"{name} disconnected: {reason}");
        });
        AddPhoneButton.Click += (_, _) =>
        {
            _pairingOverlay = !_pairingOverlay;
            UpdatePhoneState();
        };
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
        AppLog.Write(advertiser is null ? $"mDNS registration failed 0x{hr:X8}" : "mDNS: advertising _bubblelink._tcp");

        // Created right away (not on Loaded): with --minimized the window may never be shown.
        _ = CreateCameraAsync();
        ForgetLink.Click += (_, _) => ForgetPhones();
    }

    private async Task CreateCameraAsync()
    {
        var (camera, error) = await VirtualCameraDevice.CreateAsync();
        _camera = camera;
        CameraText.Text = error ?? "Virtual camera \"BubbleLink\" is ready — pick it in Discord, Zoom, Teams, OBS…";
        AppLog.Write(error ?? "virtual camera created");
    }

    /// <summary>Stops listening, advertising and removes the virtual camera (on Quit).</summary>
    public void ShutdownServices()
    {
        _server.Dispose();
        _advertiser?.Dispose();
        _camera?.Dispose();
        _camera = null;
    }

    private void ForgetPhones()
    {
        var devices = _pairing.Devices;
        if (devices.Count == 0) return;
        var answer = MessageBox.Show(this,
            $"Forget {string.Join(", ", devices.Select(d => d.Name))}?\n\n" +
            "They will need to scan the pairing code again to connect.",
            "BubbleLink", MessageBoxButton.OKCancel, MessageBoxImage.Question);
        if (answer != MessageBoxResult.OK) return;
        foreach (var d in devices) _pairing.Forget(d.Fingerprint);
        AppLog.Write($"forgot {devices.Count} paired phone(s)");
        RefreshPairing(force: false);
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
        ForgetLinkBlock.Visibility = devices.Count == 0 ? Visibility.Collapsed : Visibility.Visible;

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

        // Development aid: lets BubbleLink.FakePhone pair without a camera. Off unless the variable is set.
        var devFile = Environment.GetEnvironmentVariable("BUBBLELINK_DEV_PAIRING_FILE");
        if (!string.IsNullOrEmpty(devFile)) File.WriteAllText(devFile, uri);
    }

    /// <summary>Shows (or updates) the mode picker for one phone.</summary>
    private void ShowModes(int id, IReadOnlyList<Core.Protocol.PhoneMode> modes, int current)
    {
        if (!_names.TryGetValue(id, out var name)) return;
        if (!_modeBoxes.TryGetValue(id, out var box))
        {
            var label = new TextBlock { Text = name, Foreground = Brushes.White, Margin = new Thickness(0, 4, 0, 2) };
            box = new ComboBox { MinWidth = 230, Tag = id };
            box.SelectionChanged += (_, _) =>
            {
                if (_updatingModes || box.SelectedItem is not Core.Protocol.PhoneMode mode) return;
                _server.RequestMode((int)box.Tag, mode.Height, mode.Fps);
            };
            var row = new StackPanel { Tag = id };
            row.Children.Add(label);
            row.Children.Add(box);
            PhonesPanel.Children.Add(row);
            _modeBoxes[id] = box;
        }
        _updatingModes = true;
        box.ItemsSource = modes;
        box.SelectedIndex = current;
        _updatingModes = false;
        PhonesBorder.Visibility = Visibility.Visible;
    }

    private void RemoveModeRow(int id)
    {
        _modeBoxes.Remove(id);
        var row = PhonesPanel.Children.OfType<StackPanel>().FirstOrDefault(r => r.Tag is int t && t == id);
        if (row is not null) PhonesPanel.Children.Remove(row);
        if (PhonesPanel.Children.Count == 0) PhonesBorder.Visibility = Visibility.Collapsed;
    }

    /// <summary>Warns when Windows treats the network as Public: the firewall rule only allows Private.</summary>
    private void CheckNetworkCategory()
    {
        var publicNetworks = NetworkCategory.PublicNetworkNames();
        NetworkWarning.Visibility = publicNetworks.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        NetworkWarning.Text = publicNetworks.Count == 0 ? "" :
            $"Windows treats \"{string.Join("\", \"", publicNetworks)}\" as a Public network, so phones are blocked. " +
            "Make it Private: Settings → Network & internet → your connection → Network profile type → Private network.";
    }

    /// <summary>Waiting panel, preview and tray text follow the number of connected phones.</summary>
    private void UpdatePhoneState(string? lastEvent = null)
    {
        int count = _names.Count;
        bool streaming = count > 0;
        WaitingPanel.Visibility = !streaming || _pairingOverlay ? Visibility.Visible : Visibility.Collapsed;
        WaitingTitle.Text = streaming ? "Pair another phone" : "Waiting for phone";
        AddPhoneButton.Visibility = streaming && count < StreamServer.MaxPhones ? Visibility.Visible : Visibility.Collapsed;
        AddPhoneButton.Content = _pairingOverlay ? "Close" : "Pair another phone";
        if (!streaming)
        {
            Preview.Source = null;
            _bitmap = null;
        }
        StatusChanged?.Invoke(count switch
        {
            0 => "waiting for phone",
            1 => $"streaming from {_names.Values.First()}",
            _ => $"{count} phones, split screen",
        });
        if (lastEvent is not null && count == 0) StatsText.Text = lastEvent;
        else ShowStats();
        RefreshPairing(force: true);
    }

    private void OnFrame(Nv12Frame frame)
    {
        // The preview doesn't need more than 60 fps or more than ~1080p, whatever the phones send.
        long now = Core.MonoClock.NowUs;
        if (now - _lastPreviewUs < 1_000_000 / PreviewMaxFps - 2_000 || Volatile.Read(ref _renderQueued) != 0) return;
        _lastPreviewUs = now;
        int factor = frame.Width > 2560 ? 2 : 1;
        lock (_frameLock)
        {
            ColorConvert.Nv12ToBgraScaled(frame, factor, ref _bgra);
            _frameWidth = frame.Width / factor;
            _frameHeight = frame.Height / factor;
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
    }

    private void ShowStats()
    {
        if (_names.Count == 0) return;
        var sb = new System.Text.StringBuilder();
        bool cameraInUse = _stats.Values.Any(x => x.CameraInUse);
        sb.Append(_names.Count == 1 ? "1 phone" : $"{_names.Count} phones (split screen)")
          .Append($"   virtual camera: {(cameraInUse ? "in use" : "idle")}");
        foreach (var (id, name) in _names.OrderBy(kv => kv.Key))
        {
            sb.Append("\n\n").Append(name);
            if (!_stats.TryGetValue(id, out var s))
            {
                sb.Append("\nconnecting…");
                continue;
            }
            string latency = s.ClockSynced && !double.IsNaN(s.LatencyMs)
                ? $"{s.LatencyMs:0} ms (max {s.LatencyMaxMs:0})"
                : "syncing clock…";
            sb.Append($"  {s.RemoteAddress}  (encrypted)\n")
              .Append($"{s.Width}x{s.Height} {s.Codec} ({(s.HardwareDecode ? "GPU" : "CPU")})  {s.Fps:0.0} fps  {s.Mbps:0.0} Mbit/s");
            if (s.Phone is { } p) sb.Append($" (target {p.BitrateBps / 1e6:0.0})");
            sb.Append($"\ncapture→decoded {latency}   rtt {s.RttMs:0.0} ms");
            if (s.Phone is { } q)
                sb.Append($"\nphone: encode {q.EncoderLatencyMs} ms   battery {q.BatteryPercent}% {q.BatteryTempC:0.0} °C   " +
                          $"thermal {q.ThermalText}   dropped {q.DroppedFrames}");
        }
        StatsText.Text = sb.ToString();
    }
}
