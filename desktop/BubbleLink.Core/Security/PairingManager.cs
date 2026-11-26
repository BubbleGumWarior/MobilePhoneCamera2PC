using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace BubbleLink.Core.Security;

public sealed record PairedDevice(string Fingerprint, string Name, DateTimeOffset PairedAt);

/// <summary>
/// Owns the one-time pairing code shown in the QR and the list of paired phones
/// (%LOCALAPPDATA%\BubbleLink\paired.json).
/// </summary>
public sealed class PairingManager
{
    public static readonly TimeSpan CodeLifetime = TimeSpan.FromMinutes(10);

    private readonly string _storePath;
    private readonly object _lock = new();
    private List<PairedDevice> _devices;
    private string? _code;
    private DateTimeOffset _codeExpires;

    public PairingManager(string directory)
    {
        Directory.CreateDirectory(directory);
        _storePath = Path.Combine(directory, "paired.json");
        _devices = File.Exists(_storePath)
            ? JsonSerializer.Deserialize<List<PairedDevice>>(File.ReadAllText(_storePath)) ?? []
            : [];
    }

    /// <summary>Raised when a phone pairs (the code is then used up and replaced).</summary>
    public event Action<PairedDevice>? DevicePaired;

    public IReadOnlyList<PairedDevice> Devices
    {
        get { lock (_lock) return _devices.ToList(); }
    }

    /// <summary>The current pairing code; a fresh one is made when the old one expired or was used.</summary>
    public (string Code, DateTimeOffset Expires) CurrentCode
    {
        get
        {
            lock (_lock)
            {
                if (_code is null || DateTimeOffset.UtcNow >= _codeExpires)
                {
                    _code = Convert.ToHexString(RandomNumberGenerator.GetBytes(16)).ToLowerInvariant();
                    _codeExpires = DateTimeOffset.UtcNow + CodeLifetime;
                }
                return (_code, _codeExpires);
            }
        }
    }

    public bool IsPaired(string fingerprint)
    {
        lock (_lock) return _devices.Any(d => d.Fingerprint == fingerprint);
    }

    public string? NameOf(string fingerprint)
    {
        lock (_lock) return _devices.FirstOrDefault(d => d.Fingerprint == fingerprint)?.Name;
    }

    /// <summary>Pairs the phone if <paramref name="code"/> is the current, unexpired code.</summary>
    public bool TryPair(string code, string fingerprint, string deviceName)
    {
        PairedDevice device;
        lock (_lock)
        {
            bool valid = _code is not null && DateTimeOffset.UtcNow < _codeExpires &&
                         CryptographicOperations.FixedTimeEquals(Encoding.UTF8.GetBytes(code), Encoding.UTF8.GetBytes(_code));
            if (!valid) return false;
            _code = null;  // single use
            _devices.RemoveAll(d => d.Fingerprint == fingerprint);
            device = new PairedDevice(fingerprint, deviceName, DateTimeOffset.UtcNow);
            _devices.Add(device);
            Save();
        }
        DevicePaired?.Invoke(device);
        return true;
    }

    public void Forget(string fingerprint)
    {
        lock (_lock)
        {
            _devices.RemoveAll(d => d.Fingerprint == fingerprint);
            Save();
        }
    }

    private void Save() =>
        File.WriteAllText(_storePath, JsonSerializer.Serialize(_devices, new JsonSerializerOptions { WriteIndented = true }));

    public static string BuildPairingUri(string serverName, string serverId, string fingerprint,
        IEnumerable<string> hosts, int port, string code)
    {
        static string E(string s) => Uri.EscapeDataString(s);
        return $"bubblelink://pair?v=2&n={E(serverName)}&id={serverId}&fp={fingerprint}" +
               $"&h={E(string.Join(",", hosts))}&p={port}&t={code}";
    }
}
