using System.IO;

namespace BubbleLink.Desktop;

/// <summary>Appends diagnostics to %LOCALAPPDATA%\BubbleLink\bubblelink.log (recreated each start).</summary>
internal static class AppLog
{
    private static readonly object Lock = new();
    public static readonly string FilePath =
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "BubbleLink", "bubblelink.log");

    static AppLog()
    {
        Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
        File.WriteAllText(FilePath, "");
    }

    public static void Write(string message)
    {
        lock (Lock)
        {
            try { File.AppendAllText(FilePath, $"{DateTime.Now:HH:mm:ss.fff} {message}{Environment.NewLine}"); }
            catch (IOException) { }
        }
    }
}
