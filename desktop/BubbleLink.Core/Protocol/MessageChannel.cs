using System.Buffers.Binary;

namespace BubbleLink.Core.Protocol;

/// <summary>
/// Reads and writes framed messages (type u8, length u32 LE, payload) on a stream.
/// Reads are expected from one thread; sends are serialized and may come from any thread.
/// </summary>
public sealed class MessageChannel : IDisposable
{
    public const int MaxPayload = 8 * 1024 * 1024;

    private readonly Stream _stream;
    private readonly object _writeLock = new();
    private readonly byte[] _header = new byte[5];

    public MessageChannel(Stream stream) => _stream = stream;

    /// <summary>Reads the next message. Returns false when the peer closed the connection cleanly.</summary>
    public bool TryRead(out MessageType type, out byte[] payload)
    {
        int n = _stream.ReadAtLeast(_header, _header.Length, throwOnEndOfStream: false);
        if (n == 0)
        {
            type = default;
            payload = [];
            return false;
        }
        if (n < _header.Length) throw new EndOfStreamException("Connection closed mid-message");

        type = (MessageType)_header[0];
        int length = BinaryPrimitives.ReadInt32LittleEndian(_header.AsSpan(1));
        if (length is < 0 or > MaxPayload) throw new InvalidDataException($"Bad message length {length}");
        payload = new byte[length];
        _stream.ReadExactly(payload);
        return true;
    }

    public void Send(MessageType type, ReadOnlySpan<byte> payload)
    {
        var buffer = new byte[5 + payload.Length];  // one write => one TCP segment burst
        buffer[0] = (byte)type;
        BinaryPrimitives.WriteInt32LittleEndian(buffer.AsSpan(1), payload.Length);
        payload.CopyTo(buffer.AsSpan(5));
        lock (_writeLock)
        {
            _stream.Write(buffer);
            _stream.Flush();
        }
    }

    public void Dispose() => _stream.Dispose();
}
