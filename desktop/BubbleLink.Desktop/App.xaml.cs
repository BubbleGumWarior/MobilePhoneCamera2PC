using System.IO;
using System.Windows;

namespace BubbleLink.Desktop;

/// <summary>
/// Single-instance tray app. The "BubbleLink" camera only exists while this process runs, so
/// closing the window just hides it; Quit is in the tray menu.
///
/// Command line: --minimized  start hidden in the tray (used by Start with Windows).
/// </summary>
public partial class App : Application
{
    private const string InstanceName = "BubbleLink.Desktop.SingleInstance";
    private const string ShowEventName = "BubbleLink.Desktop.Show";

    private Mutex? _instance;
    private EventWaitHandle? _showEvent;
    private System.Windows.Forms.NotifyIcon? _tray;
    private MainWindow? _window;
    private bool _quitting;
    private bool _toldAboutTray;

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);

        _instance = new Mutex(initiallyOwned: true, InstanceName, out bool first);
        if (!first)
        {
            // Already running: bring that one to the front instead.
            try { EventWaitHandle.OpenExisting(ShowEventName).Set(); } catch (WaitHandleCannotBeOpenedException) { }
            Shutdown();
            return;
        }
        _showEvent = new EventWaitHandle(false, EventResetMode.AutoReset, ShowEventName);
        new Thread(() =>
        {
            while (_showEvent.WaitOne()) Dispatcher.BeginInvoke(ShowWindow);
        }) { IsBackground = true, Name = "BubbleLink show requests" }.Start();

        _window = new MainWindow();
        _window.StatusChanged += text => { if (_tray is not null) _tray.Text = Truncate($"BubbleLink — {text}", 63); };
        _window.Closing += (_, args) =>
        {
            if (_quitting) return;
            args.Cancel = true;
            _window.Hide();
            if (!_toldAboutTray)
            {
                _toldAboutTray = true;
                _tray?.ShowBalloonTip(4000, "BubbleLink is still running",
                    "The BubbleLink camera stays available. Use the tray icon to open or quit.",
                    System.Windows.Forms.ToolTipIcon.Info);
            }
        };

        _tray = new System.Windows.Forms.NotifyIcon
        {
            Icon = LoadIcon(),
            Text = "BubbleLink — waiting for phone",
            Visible = true,
            ContextMenuStrip = new System.Windows.Forms.ContextMenuStrip(),
        };
        _tray.ContextMenuStrip.Items.Add("Open BubbleLink", null, (_, _) => ShowWindow());
        _tray.ContextMenuStrip.Items.Add(new System.Windows.Forms.ToolStripSeparator());
        _tray.ContextMenuStrip.Items.Add("Quit (removes the BubbleLink camera)", null, (_, _) => Quit());
        _tray.DoubleClick += (_, _) => ShowWindow();

        if (!e.Args.Contains("--minimized", StringComparer.OrdinalIgnoreCase)) ShowWindow();
    }

    private void ShowWindow()
    {
        if (_window is null) return;
        _window.Show();
        if (_window.WindowState == WindowState.Minimized) _window.WindowState = WindowState.Normal;
        _window.Activate();
    }

    private void Quit()
    {
        _quitting = true;
        _window?.ShutdownServices();
        _window?.Close();
        if (_tray is not null)
        {
            _tray.Visible = false;
            _tray.Dispose();
        }
        Shutdown();
    }

    protected override void OnExit(ExitEventArgs e)
    {
        _instance?.Dispose();
        base.OnExit(e);
    }

    private static System.Drawing.Icon LoadIcon()
    {
        string path = Path.Combine(AppContext.BaseDirectory, "bubblelink.ico");
        return File.Exists(path) ? new System.Drawing.Icon(path, System.Windows.Forms.SystemInformation.SmallIconSize) : System.Drawing.SystemIcons.Application;
    }

    private static string Truncate(string s, int max) => s.Length <= max ? s : s[..(max - 1)] + "…";
}
