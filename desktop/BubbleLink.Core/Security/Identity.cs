using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;

namespace BubbleLink.Core.Security;

/// <summary>
/// The PC's long-lived TLS identity: a self-signed ECDSA P-256 certificate, created on first run
/// and stored DPAPI-encrypted (readable only by this Windows user).
/// </summary>
public static class Identity
{
    private static readonly byte[] Entropy = "BubbleLink identity v1"u8.ToArray();

    public static X509Certificate2 LoadOrCreate(string directory, string commonName)
    {
        Directory.CreateDirectory(directory);
        string path = Path.Combine(directory, "identity.pfx");
        if (File.Exists(path))
        {
            try
            {
                var pfx = ProtectedData.Unprotect(File.ReadAllBytes(path), Entropy, DataProtectionScope.CurrentUser);
                return Load(pfx);
            }
            catch (CryptographicException)
            {
                // Unreadable (e.g. profile restored on another machine): make a new identity.
                // Paired phones will have to pair again, which is the safe outcome.
                File.Move(path, path + ".broken", overwrite: true);
            }
        }

        using var key = ECDsa.Create(ECCurve.NamedCurves.nistP256);
        var request = new CertificateRequest($"CN={commonName}", key, HashAlgorithmName.SHA256);
        request.CertificateExtensions.Add(new X509KeyUsageExtension(X509KeyUsageFlags.DigitalSignature, critical: false));
        request.CertificateExtensions.Add(new X509EnhancedKeyUsageExtension(
            [new Oid("1.3.6.1.5.5.7.3.1"), new Oid("1.3.6.1.5.5.7.3.2")], critical: false));  // server + client auth
        using var cert = request.CreateSelfSigned(DateTimeOffset.UtcNow.AddDays(-1), DateTimeOffset.UtcNow.AddYears(25));
        var bytes = cert.Export(X509ContentType.Pfx);
        File.WriteAllBytes(path, ProtectedData.Protect(bytes, Entropy, DataProtectionScope.CurrentUser));
        return Load(bytes);
    }

    // Windows' TLS stack (SChannel) needs the private key in a key container, not ephemeral.
    private static X509Certificate2 Load(byte[] pfx) => new(pfx, (string?)null, X509KeyStorageFlags.UserKeySet);

    /// <summary>SHA-256 of the DER certificate, lowercase hex.</summary>
    public static string Fingerprint(X509Certificate cert) =>
        Convert.ToHexString(SHA256.HashData(cert.GetRawCertData())).ToLowerInvariant();

    /// <summary>Short id advertised over mDNS so phones can find their paired PC.</summary>
    public static string ServerId(string fingerprint) => fingerprint[..16];
}
