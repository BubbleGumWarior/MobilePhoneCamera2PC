using BubbleLink.Core.Media;

namespace BubbleLink.Core.Net;

/// <summary>
/// Decides what the virtual camera and the preview show, on its own output thread so phone
/// sessions only decode.
/// One phone: each new frame goes straight out (no compositing; at most 120 fps to the camera).
/// Two to four phones: a 60 fps compositor tiles the latest frame of each phone into one picture,
/// in connection order — side by side for two, two-over-one for three, a 2x2 grid for four.
/// Sessions hand frames over by swapping buffers, so nothing is copied on their thread.
/// </summary>
public sealed class FrameRouter : IDisposable
{
    public const int CompositeFps = 60;  // split screen
    public const int MaxCameraFps = 120; // the virtual camera's highest format
    private static readonly long StaleUs = 1_000_000;

    private sealed class Slot
    {
        public required int Id;
        public Nv12Frame Latest = new();
        public long UpdatedUs;
        public bool HasFrame;
        public bool Fresh;  // not yet output (single-phone mode)
    }

    private readonly object _lock = new();
    private readonly List<Slot> _slots = [];
    private readonly VirtualCameraFeed? _camera;
    private readonly Nv12Frame _canvas = new();
    private Nv12Frame _single = new();
    private readonly AutoResetEvent _wake = new(false);
    private readonly Thread _output;
    private readonly HighResolutionTimer _timer = new();
    private volatile bool _stop;
    private long _lastPublishUs;

    public FrameRouter(bool publishToCamera)
    {
        if (publishToCamera) _camera = new VirtualCameraFeed();
        _output = new Thread(OutputLoop) { IsBackground = true, Name = "BubbleLink output" };
        _output.Start();
    }

    /// <summary>The picture to show, raised on the output thread; the buffer is reused after return.</summary>
    public event Action<Nv12Frame>? OutputFrame;

    public bool CameraInUse { get; private set; }

    public void Add(int id)
    {
        lock (_lock)
            if (_slots.All(s => s.Id != id)) _slots.Add(new Slot { Id = id });
        _wake.Set();
    }

    public void Remove(int id)
    {
        lock (_lock) _slots.RemoveAll(s => s.Id == id);
        _wake.Set();
    }

    /// <summary>
    /// Hands over a decoded (and rotated) frame. The caller gets back a buffer to reuse in
    /// <paramref name="frame"/> (ownership is swapped, nothing is copied).
    /// </summary>
    public void Submit(int id, ref Nv12Frame frame)
    {
        lock (_lock)
        {
            var slot = _slots.Find(s => s.Id == id);
            if (slot is null) return;
            (slot.Latest, frame) = (frame, slot.Latest);
            slot.UpdatedUs = MonoClock.NowUs;
            slot.HasFrame = true;
            slot.Fresh = true;
        }
        _wake.Set();
    }

    private void OutputLoop()
    {
        long interval = 1_000_000 / CompositeFps;
        long directInterval = 1_000_000 / MaxCameraFps;
        long nextCompose = MonoClock.NowUs;
        while (!_stop)
        {
            int count;
            lock (_lock) count = _slots.Count;

            if (count <= 1)
            {
                _wake.WaitOne(100);
                Nv12Frame? frame = null;
                lock (_lock)
                {
                    if (_slots.Count == 1 && _slots[0].Fresh)
                    {
                        var slot = _slots[0];
                        (_single, slot.Latest) = (slot.Latest, _single);
                        slot.Fresh = false;
                        frame = _single;
                    }
                }
                if (frame is null) continue;
                // The camera never shows more than 120 fps, so don't copy more than that into it.
                long now = MonoClock.NowUs;
                if (_camera is not null && now - _lastPublishUs >= directInterval - 1_000)
                {
                    _lastPublishUs = now;
                    CameraInUse = _camera.Publish(frame);
                }
                OutputFrame?.Invoke(frame);
            }
            else
            {
                nextCompose += interval;
                long wait = nextCompose - MonoClock.NowUs;
                if (wait > 0) Thread.Sleep(TimeSpan.FromMicroseconds(wait));
                else if (wait < -interval) nextCompose = MonoClock.NowUs;  // fell behind: don't burst
                lock (_lock)
                {
                    if (_slots.Count < 2) continue;
                    ComposeLocked();
                }
                if (_camera is not null) CameraInUse = _camera.Publish(_canvas);
                OutputFrame?.Invoke(_canvas);
            }
        }
    }

    private void ComposeLocked()
    {
        // 4K canvas once any phone sends 1440p or more, so its detail survives; else 1080p.
        bool big = _slots.Any(s => s.HasFrame && s.Latest.Height >= 1440);
        int w = big ? 3840 : 1920, h = big ? 2160 : 1080;
        if (_canvas.Width != w || _canvas.Height != h || _canvas.Data.Length < w * h * 3 / 2)
        {
            _canvas.Data = new byte[w * h * 3 / 2];
            _canvas.Width = w;
            _canvas.Height = h;
        }
        Canvas.Fill(_canvas, 0, 0, w, h, 16, 128, 128);  // black

        var rects = Layout(_slots.Count, w, h);
        long now = MonoClock.NowUs;
        for (int i = 0; i < _slots.Count && i < rects.Length; i++)
        {
            var (x, y, rw, rh) = rects[i];
            var slot = _slots[i];
            if (slot.HasFrame && now - slot.UpdatedUs < StaleUs)
                Canvas.BlitFit(slot.Latest, _canvas, x, y, rw, rh);
            else
                Canvas.Fill(_canvas, x, y, rw, rh, 40, 128, 128);  // dark grey: waiting for this phone
        }
    }

    /// <summary>Tile rectangles for n phones on a w x h canvas, with small gaps.</summary>
    public static (int X, int Y, int W, int H)[] Layout(int n, int w, int h)
    {
        int g = (h / 108) & ~1;  // ~10 px at 1080p
        int halfW = (w - 3 * g) / 2, halfH = (h - 3 * g) / 2;
        return n switch
        {
            <= 1 => [(0, 0, w, h)],
            2 => [(g, g, halfW, h - 2 * g), (2 * g + halfW, g, halfW, h - 2 * g)],
            3 => [(g, g, halfW, halfH), (2 * g + halfW, g, halfW, halfH), ((w - halfW) / 2, 2 * g + halfH, halfW, halfH)],
            _ => [(g, g, halfW, halfH), (2 * g + halfW, g, halfW, halfH),
                  (g, 2 * g + halfH, halfW, halfH), (2 * g + halfW, 2 * g + halfH, halfW, halfH)],
        };
    }

    public void Dispose()
    {
        _stop = true;
        _wake.Set();
        _output.Join(1000);
        _camera?.Dispose();
        _timer.Dispose();
    }
}
