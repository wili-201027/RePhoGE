using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Net.Sockets;
using System.Text;
using System.Text.Json;

namespace RePhoGE.Editor.Services;

public sealed class RuntimeBridgeClient : IAsyncDisposable
{
    private const int ProtocolVersion = 1;
    private const int MaximumMessageBytes = 16 * 1024 * 1024;
    private readonly TcpClient _client = new();
    private readonly string _role;

    public RuntimeBridgeClient(string role = "editor")
    {
        if (role is not ("editor" or "widget-host" or "ai"))
            throw new ArgumentOutOfRangeException(nameof(role));
        _role = role;
    }
    private readonly SemaphoreSlim _sendGate = new(1, 1);
    private CancellationTokenSource? _receiveCancellation;
    private Task? _receiveTask;
    private NetworkStream? _stream;
    private long _requestId;

    public event EventHandler<JsonElement>? MessageReceived;
    public bool IsConnected => _client.Connected && _stream is not null;

    public async Task ConnectToLatestAsync(CancellationToken cancellationToken = default)
    {
        if (IsConnected) return;

        var directory = Path.Combine(Path.GetTempPath(), "RePhoGE");
        if (!Directory.Exists(directory))
            throw new DirectoryNotFoundException(
                "No RePhoGE runtime endpoint directory exists. Start the engine first.");

        var endpointPath = Directory.EnumerateFiles(directory, "runtime-*.endpoint")
            .Select(path => new FileInfo(path))
            .OrderByDescending(file => file.LastWriteTimeUtc)
            .Select(file => file.FullName)
            .FirstOrDefault();

        if (endpointPath is null)
            throw new FileNotFoundException(
                "No runtime endpoint was found. Start the RePhoGE engine first.");

        var lines = await File.ReadAllLinesAsync(endpointPath, cancellationToken);
        if (lines.Length < 4 || lines[0] != "RePhoGE-Bridge 1" ||
            lines[1] != "127.0.0.1" ||
            !ushort.TryParse(lines[2], out var port) ||
            lines[3].Length != 64)
        {
            throw new InvalidDataException("Invalid RePhoGE bridge endpoint file.");
        }

        await _client.ConnectAsync("127.0.0.1", port, cancellationToken);
        _stream = _client.GetStream();

        await WriteMessageAsync(new
        {
            type = "auth",
            protocol = ProtocolVersion,
            role = _role,
            token = lines[3]
        }, cancellationToken);

        using var response = await ReadMessageAsync(cancellationToken);
        if (!response.RootElement.TryGetProperty("ok", out var ok) || !ok.GetBoolean())
            throw new UnauthorizedAccessException("The engine rejected the editor bridge token.");

        _receiveCancellation = CancellationTokenSource.CreateLinkedTokenSource(
            cancellationToken);
        _receiveTask = Task.Run(
            () => ReceiveLoopAsync(_receiveCancellation.Token),
            CancellationToken.None);
    }

    public async Task SendAsync<T>(
        T message,
        CancellationToken cancellationToken = default)
    {
        if (!IsConnected)
            throw new InvalidOperationException("The editor is not connected to a runtime.");

        await WriteMessageAsync(message, cancellationToken);
    }

    public long NextRequestId() => Interlocked.Increment(ref _requestId);

    private async Task WriteMessageAsync<T>(T message, CancellationToken token)
    {
        var stream = _stream ?? throw new InvalidOperationException("Bridge is not connected.");
        var payload = JsonSerializer.SerializeToUtf8Bytes(message);
        if (payload.Length == 0 || payload.Length > MaximumMessageBytes)
            throw new InvalidDataException("Bridge message exceeds the 16 MiB protocol limit.");

        var prefix = new byte[4];
        BinaryPrimitives.WriteUInt32BigEndian(prefix, checked((uint)payload.Length));
        await _sendGate.WaitAsync(token);
        try
        {
            await stream.WriteAsync(prefix, token);
            await stream.WriteAsync(payload, token);
            await stream.FlushAsync(token);
        }
        finally
        {
            _sendGate.Release();
        }
    }

    private async Task<JsonDocument> ReadMessageAsync(CancellationToken token)
    {
        var stream = _stream ?? throw new InvalidOperationException("Bridge is not connected.");
        var prefix = new byte[4];
        await ReadExactlyAsync(stream, prefix, token);
        var length = BinaryPrimitives.ReadUInt32BigEndian(prefix);
        if (length == 0 || length > MaximumMessageBytes)
            throw new InvalidDataException("Invalid bridge message length.");

        var payload = new byte[checked((int)length)];
        await ReadExactlyAsync(stream, payload, token);
        return JsonDocument.Parse(payload);
    }

    private static async Task ReadExactlyAsync(
        Stream stream,
        Memory<byte> buffer,
        CancellationToken token)
    {
        var offset = 0;
        while (offset < buffer.Length)
        {
            var count = await stream.ReadAsync(buffer[offset..], token);
            if (count == 0)
                throw new EndOfStreamException("The runtime bridge closed the connection.");
            offset += count;
        }
    }

    private async Task ReceiveLoopAsync(CancellationToken token)
    {
        try
        {
            while (!token.IsCancellationRequested)
            {
                using var document = await ReadMessageAsync(token);
                MessageReceived?.Invoke(this, document.RootElement.Clone());
            }
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        catch (IOException) { }
        catch (SocketException) { }
    }

    public async ValueTask DisposeAsync()
    {
        if (_receiveCancellation is not null)
        {
            await _receiveCancellation.CancelAsync();
            _client.Close();
            if (_receiveTask is not null)
            {
                try { await _receiveTask; }
                catch (OperationCanceledException) { }
            }
            _receiveCancellation.Dispose();
            _receiveCancellation = null;
        }
        _stream?.Dispose();
        _stream = null;
        _client.Dispose();
        _sendGate.Dispose();
    }
}
