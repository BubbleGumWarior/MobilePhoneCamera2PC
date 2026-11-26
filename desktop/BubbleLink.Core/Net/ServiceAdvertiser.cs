using BubbleLink.Core.Media;

namespace BubbleLink.Core.Net;

/// <summary>Announces this PC as "_bubblelink._tcp" on the local network (mDNS) while alive.</summary>
public sealed class ServiceAdvertiser : IDisposable
{
    private IntPtr _handle;

    private ServiceAdvertiser(IntPtr handle) => _handle = handle;

    /// <returns>The advertiser, or null with an HRESULT if Windows refused the registration.</returns>
    public static (ServiceAdvertiser? Advertiser, int HResult) Start(string instanceName, int port, string serverId)
    {
        int hr = Native.pcn_mdns_register(instanceName, (ushort)port, serverId, out var handle);
        return hr >= 0 ? (new ServiceAdvertiser(handle), hr) : (null, hr);
    }

    public void Dispose()
    {
        var handle = Interlocked.Exchange(ref _handle, IntPtr.Zero);
        if (handle != IntPtr.Zero) Native.pcn_mdns_unregister(handle);
    }
}
