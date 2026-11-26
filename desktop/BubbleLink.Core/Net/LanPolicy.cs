using System.Net;
using System.Net.NetworkInformation;
using System.Net.Sockets;

namespace BubbleLink.Core.Net;

/// <summary>"Same network only": which peers may connect, and which addresses to advertise.</summary>
public static class LanPolicy
{
    /// <summary>
    /// True for loopback, or a private IPv4 address inside the subnet of one of this PC's
    /// active interfaces.
    /// </summary>
    public static bool IsAllowedPeer(IPAddress remote, out string reason)
    {
        if (remote.IsIPv4MappedToIPv6) remote = remote.MapToIPv4();
        reason = "";
        if (IPAddress.IsLoopback(remote)) return true;
        if (remote.AddressFamily != AddressFamily.InterNetwork)
        {
            reason = "not IPv4";
            return false;
        }
        if (!IsPrivate(remote))
        {
            reason = "not a private (LAN) address";
            return false;
        }
        foreach (var (address, mask) in LocalIPv4())
        {
            if (SameSubnet(remote, address, mask)) return true;
        }
        reason = "not on this PC's local network";
        return false;
    }

    /// <summary>Private IPv4 addresses of active interfaces, to put in the pairing QR code.</summary>
    public static IReadOnlyList<IPAddress> AdvertisedAddresses() =>
        LocalIPv4().Select(x => x.Address).Where(IsPrivate).Distinct().ToList();

    public static bool IsPrivate(IPAddress a)
    {
        var b = a.GetAddressBytes();
        return b.Length == 4 && (b[0] == 10 ||
                                 (b[0] == 172 && b[1] >= 16 && b[1] <= 31) ||
                                 (b[0] == 192 && b[1] == 168) ||
                                 (b[0] == 169 && b[1] == 254));
    }

    private static IEnumerable<(IPAddress Address, IPAddress Mask)> LocalIPv4() =>
        NetworkInterface.GetAllNetworkInterfaces()
            .Where(n => n.OperationalStatus == OperationalStatus.Up &&
                        n.NetworkInterfaceType != NetworkInterfaceType.Loopback)
            .SelectMany(n => n.GetIPProperties().UnicastAddresses)
            .Where(u => u.Address.AddressFamily == AddressFamily.InterNetwork && u.IPv4Mask is not null)
            .Select(u => (u.Address, u.IPv4Mask));

    private static bool SameSubnet(IPAddress a, IPAddress b, IPAddress mask)
    {
        var x = a.GetAddressBytes();
        var y = b.GetAddressBytes();
        var m = mask.GetAddressBytes();
        for (int i = 0; i < 4; i++)
            if ((x[i] & m[i]) != (y[i] & m[i])) return false;
        return true;
    }
}
