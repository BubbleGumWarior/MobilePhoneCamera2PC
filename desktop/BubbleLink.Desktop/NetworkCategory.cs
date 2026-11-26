using System.Runtime.InteropServices;

namespace BubbleLink.Desktop;

/// <summary>Reads Windows' network profile type (Public / Private / Domain) of connected networks.</summary>
internal static class NetworkCategory
{
    private static readonly Guid NetworkListManagerClsid = new("DCB00C01-570F-4A9B-8D69-199FDBA5723B");
    private const int ConnectedNetworks = 1;  // NLM_ENUM_NETWORK_CONNECTED
    private const int Public = 0;              // NLM_NETWORK_CATEGORY_PUBLIC

    /// <summary>Names of connected networks Windows treats as Public (empty if none, or unknown).</summary>
    public static List<string> PublicNetworkNames()
    {
        var names = new List<string>();
        try
        {
            var type = Type.GetTypeFromCLSID(NetworkListManagerClsid);
            if (type is null) return names;
            dynamic manager = Activator.CreateInstance(type)!;
            foreach (dynamic network in manager.GetNetworks(ConnectedNetworks))
            {
                if ((int)network.GetCategory() == Public) names.Add((string)network.GetName());
            }
        }
        catch (Exception ex) when (ex is COMException or InvalidCastException or Microsoft.CSharp.RuntimeBinder.RuntimeBinderException)
        {
            // Unknown: don't warn.
        }
        return names;
    }
}
