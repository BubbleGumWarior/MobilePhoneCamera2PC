using System.Diagnostics;

namespace PhoneCam.Core;

/// <summary>Monotonic microsecond clock.</summary>
public static class MonoClock
{
    private static readonly long Frequency = Stopwatch.Frequency;

    public static long NowUs
    {
        get
        {
            long t = Stopwatch.GetTimestamp();
            return t / Frequency * 1_000_000 + t % Frequency * 1_000_000 / Frequency;
        }
    }
}

/// <summary>
/// Estimates the phone-clock minus PC-clock offset from PING/PONG round trips, using the
/// lowest-RTT sample of the last few (that sample has the least queuing error).
/// </summary>
public sealed class ClockSync
{
    private const int Window = 10;
    private readonly Queue<(long Rtt, long Offset)> _samples = new();
    private readonly object _lock = new();

    public bool HasEstimate { get; private set; }
    public long OffsetUs { get; private set; }
    public long RttUs { get; private set; }

    /// <param name="t1">PC time the ping was sent</param>
    /// <param name="t2">phone time the ping was answered</param>
    /// <param name="t3">PC time the pong arrived</param>
    public void AddSample(long t1, long t2, long t3)
    {
        long rtt = t3 - t1;
        if (rtt < 0) return;
        lock (_lock)
        {
            _samples.Enqueue((rtt, t2 - (t1 + t3) / 2));
            while (_samples.Count > Window) _samples.Dequeue();
            var best = _samples.MinBy(s => s.Rtt);
            OffsetUs = best.Offset;
            RttUs = rtt;
            HasEstimate = true;
        }
    }

    /// <summary>Converts a phone timestamp to PC clock time.</summary>
    public long ToPcTime(long phoneTimeUs) => phoneTimeUs - OffsetUs;

    public void Reset()
    {
        lock (_lock)
        {
            _samples.Clear();
            HasEstimate = false;
        }
    }
}
