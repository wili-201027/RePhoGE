using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Text;

namespace RePhoGE.Editor.Services;

public sealed record EngineRuntimeMetrics(
    int FramesPerSecond,
    int WorldObjects,
    bool IsPaused = false,
    int RenderScaleIndex = 1,
    bool FxaaEnabled = false,
    bool FpsVisible = true,
    bool FogEnabled = true,
    int TaauDebugMode = 0,
    bool IsPreviewOnly = true);

/// <summary>
/// Starts the actual native RePhoGE renderer as a child HWND of the WPF
/// viewport and keeps a serialized, request/response named-pipe connection.
/// </summary>
public sealed class EngineHostService : IDisposable
{
    private readonly SemaphoreSlim _commandGate = new(1, 1);
    private NamedPipeServerStream? _pipe;
    private StreamReader? _reader;
    private StreamWriter? _writer;
    private Process? _process;
    private string? _pendingWorldPath;
    private bool _disposed;
    private string _status = "ENGINE NOT STARTED";
    private long _runtimeWindowHandle;

    public event EventHandler? StatusChanged;

    public string Status => _status;
    public bool IsConnected => _pipe?.IsConnected == true && _process is { HasExited: false };
    public IntPtr RuntimeWindowHandle => new(Interlocked.Read(ref _runtimeWindowHandle));

    public async Task StartAsync(IntPtr parentHwnd)
    {
        if (_disposed || IsConnected) return;
        if (_process is { HasExited: true } exitedProcess)
        {
            _process = null;
            try { exitedProcess.Dispose(); } catch (InvalidOperationException) { }
            _writer?.Dispose();
            _reader?.Dispose();
            _pipe?.Dispose();
            _writer = null;
            _reader = null;
            _pipe = null;
            Interlocked.Exchange(ref _runtimeWindowHandle, 0);
        }
        if (_process is not null) return;
        if (!OperatingSystem.IsWindows())
        {
            SetStatus("THE NATIVE VIEWPORT HOST REQUIRES WINDOWS");
            return;
        }
        if (parentHwnd == IntPtr.Zero)
        {
            SetStatus("INVALID VIEWPORT WINDOW HANDLE");
            return;
        }

        try
        {
            var executable = FindEngineExecutable();
            if (executable is null)
            {
                SetStatus("ENGINE NOT FOUND — SET REPHOGE_ENGINE_EXE OR BUILD Game3DBase.exe");
                return;
            }

            var pipeName = $"RePhoGE.Editor.{Guid.NewGuid():N}";
            _pipe = new NamedPipeServerStream(
                pipeName,
                PipeDirection.InOut,
                1,
                PipeTransmissionMode.Byte,
                PipeOptions.Asynchronous | PipeOptions.CurrentUserOnly);

            var startInfo = new ProcessStartInfo
            {
                FileName = executable,
                WorkingDirectory = Path.GetDirectoryName(executable)!,
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
            };
            startInfo.ArgumentList.Add($"--editor-parent-hwnd={parentHwnd.ToInt64()}");
            startInfo.ArgumentList.Add($"--editor-pipe=\\\\.\\pipe\\{pipeName}");

            var startedProcess = new Process { StartInfo = startInfo, EnableRaisingEvents = true };
            _process = startedProcess;
            startedProcess.Exited += (_, _) =>
            {
                var exitCode = -1;
                try { exitCode = startedProcess.ExitCode; } catch (InvalidOperationException) { }
                Interlocked.Exchange(ref _runtimeWindowHandle, 0);
                SetStatus($"RUNTIME EXITED (CODE {exitCode})");
            };
            startedProcess.OutputDataReceived += (_, e) =>
            {
                if (!string.IsNullOrWhiteSpace(e.Data)) SetStatus($"RUNTIME: {e.Data}");
            };
            startedProcess.ErrorDataReceived += (_, e) =>
            {
                if (!string.IsNullOrWhiteSpace(e.Data)) SetStatus($"RUNTIME ERROR: {e.Data}");
            };
            if (!startedProcess.Start()) throw new InvalidOperationException("Could not start Game3DBase.exe.");
            startedProcess.BeginOutputReadLine();
            startedProcess.BeginErrorReadLine();
            SetStatus("STARTING VULKAN RUNTIME…");

            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(25));
            await _pipe.WaitForConnectionAsync(timeout.Token).ConfigureAwait(false);
            _reader = new StreamReader(_pipe, new UTF8Encoding(false), false, 4096, leaveOpen: true);
            _writer = new StreamWriter(_pipe, new UTF8Encoding(false), 4096, leaveOpen: true)
            {
                AutoFlush = true,
                NewLine = "\n"
            };

            var hello = await _reader.ReadLineAsync(timeout.Token).ConfigureAwait(false);
            if (hello != "READY\t1")
                throw new IOException($"Unexpected native runtime handshake: {hello ?? "<closed>"}");

            var windowLine = await _reader.ReadLineAsync(timeout.Token).ConfigureAwait(false);
            if (windowLine is null || !windowLine.StartsWith("WINDOW\t", StringComparison.Ordinal))
                throw new IOException("The native runtime did not provide its viewport HWND.");
            if (!long.TryParse(windowLine.AsSpan("WINDOW\t".Length), out var hwnd) || hwnd == 0)
                throw new IOException("The native runtime provided an invalid viewport HWND.");

            Interlocked.Exchange(ref _runtimeWindowHandle, hwnd);
            SetStatus("VULKAN RUNTIME CONNECTED");

            if (!string.IsNullOrWhiteSpace(_pendingWorldPath))
            {
                var loaded = await SendAsync($"LOAD\t{EncodeField(_pendingWorldPath)}").ConfigureAwait(false);
                SetStatus(loaded ? $"LIVE SCENE: {Path.GetFileName(_pendingWorldPath)}" : "RUNTIME COULD NOT LOAD THE WORLD");
            }
        }
        catch (Exception exception) when (
            exception is IOException or InvalidOperationException or UnauthorizedAccessException or
            OperationCanceledException or System.ComponentModel.Win32Exception)
        {
            await StopAsync(sendStop: false).ConfigureAwait(false);
            SetStatus($"RUNTIME START FAILED: {exception.Message}");
        }
    }

    public async Task<bool> LoadWorldAsync(string path)
    {
        if (string.IsNullOrWhiteSpace(path)) return false;
        _pendingWorldPath = Path.GetFullPath(path);
        if (!IsConnected)
        {
            SetStatus("WORLD QUEUED — WAITING FOR NATIVE RUNTIME");
            return true;
        }
        var result = await SendAsync($"LOAD\t{EncodeField(_pendingWorldPath)}").ConfigureAwait(false);
        SetStatus(result ? $"LIVE SCENE: {Path.GetFileName(_pendingWorldPath)}" : "RUNTIME REJECTED THE WORLD FILE");
        return result;
    }

    public Task<bool> LoadVisualScriptAsync(string path)
    {
        if (string.IsNullOrWhiteSpace(path)) return Task.FromResult(false);
        var fullPath = Path.GetFullPath(path);
        return IsConnected
            ? SendAsync($"LOAD_SCRIPT\t{EncodeField(fullPath)}")
            : Task.FromResult(false);
    }

    public Task<bool> FireScriptEventAsync(string eventName)
    {
        if (string.IsNullOrWhiteSpace(eventName)) return Task.FromResult(false);
        return IsConnected
            ? SendAsync($"FIRE_SCRIPT\t{EncodeField(eventName)}")
            : Task.FromResult(false);
    }

    public Task<bool> SelectObjectAsync(string objectName)
    {
        if (!IsConnected) return Task.FromResult(false);
        return SendAsync($"SELECT\t{EncodeField(objectName)}");
    }

    public Task<bool> SetPropertyAsync(string objectName, string propertyName, string value)
    {
        if (!IsConnected) return Task.FromResult(false);
        return SendAsync($"SET\t{EncodeField(objectName)}\t{EncodeField(propertyName)}\t{EncodeField(value)}");
    }

    public Task<bool> AddObjectAsync(string className, string objectName)
    {
        if (!IsConnected) return Task.FromResult(false);
        return SendAsync($"ADD\t{EncodeField(className)}\t{EncodeField(objectName)}");
    }

    public Task<bool> RemoveObjectAsync(string objectName)
    {
        if (!IsConnected) return Task.FromResult(false);
        return SendAsync($"REMOVE\t{EncodeField(objectName)}");
    }

    public Task<bool> SaveAsync()
    {
        if (!IsConnected) return Task.FromResult(false);
        return SendAsync("SAVE");
    }

    public Task<bool> UnloadWorldAsync()
    {
        _pendingWorldPath = null;
        if (!IsConnected) return Task.FromResult(true);
        return SendAsync("UNLOAD");
    }

    public Task<bool> SetPausedAsync(bool paused) =>
        SendAsync($"PAUSE\t{(paused ? "1" : "0")}");

    public Task<bool> SetPreviewOnlyAsync(bool previewOnly) =>
        SendAsync($"PREVIEW\t{(previewOnly ? "1" : "0")}");

    public async Task<bool> PlayAsync()
    {
        if (!await SetPreviewOnlyAsync(false).ConfigureAwait(false)) return false;
        return await SetPausedAsync(false).ConfigureAwait(false);
    }

    public Task<bool> SetRenderScaleAsync(int index) =>
        SendAsync($"RENDER_SCALE\t{Math.Clamp(index, 0, 2)}");

    public Task<bool> SetFxaaEnabledAsync(bool enabled) =>
        SendAsync($"FXAA\t{(enabled ? "1" : "0")}");

    public Task<bool> SetFpsVisibleAsync(bool visible) =>
        SendAsync($"FPS\t{(visible ? "1" : "0")}");

    public Task<bool> SetFogEnabledAsync(bool enabled) =>
        SendAsync($"FOG\t{(enabled ? "1" : "0")}");

    public Task<bool> SetDebugViewAsync(int mode) =>
        SendAsync($"DEBUG\\t{Math.Clamp(mode, 0, 7)}");

    public Task<bool> SetTaauDebugModeAsync(int mode) =>
        SendAsync($"TAAU\t{Math.Clamp(mode, 0, 2)}");

    public async Task<EngineRuntimeMetrics?> GetMetricsAsync()
    {
        var response = await ExchangeAsync("METRICS").ConfigureAwait(false);
        if (response is null) return null;
        var fields = response.Split('\t');
        if (fields.Length != 11 || fields[0] != "OK" || fields[1] != "METRICS" ||
            !int.TryParse(fields[2], out var fps) || !int.TryParse(fields[3], out var objects) ||
            !int.TryParse(fields[5], out var scale) || !int.TryParse(fields[9], out var taauMode))
            return null;
        return new EngineRuntimeMetrics(
            Math.Max(0, fps), Math.Max(0, objects),
            fields[4] == "1", Math.Clamp(scale, 0, 2),
            fields[6] == "1", fields[7] == "1", fields[8] == "1",
            Math.Clamp(taauMode, 0, 2),
            fields[10] == "1");
    }

    private async Task<bool> SendAsync(string command)
    {
        var response = await ExchangeAsync(command).ConfigureAwait(false);
        return response?.StartsWith("OK\t", StringComparison.Ordinal) == true;
    }

    private async Task<string?> ExchangeAsync(string command)
    {
        await _commandGate.WaitAsync().ConfigureAwait(false);
        try
        {
            if (!IsConnected || _reader is null || _writer is null) return null;
            await _writer.WriteLineAsync(command).ConfigureAwait(false);
            using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(8));
            var response = await _reader.ReadLineAsync(timeout.Token).ConfigureAwait(false);
            if (response is null)
            {
                SetStatus("NATIVE RUNTIME DISCONNECTED");
                return null;
            }
            if (!response.StartsWith("OK\t", StringComparison.Ordinal))
                SetStatus($"RUNTIME REJECTED COMMAND: {response}");
            return response;
        }
        catch (Exception exception) when (
            exception is IOException or ObjectDisposedException or TimeoutException or OperationCanceledException)
        {
            SetStatus($"RUNTIME COMMUNICATION ERROR: {exception.Message}");
            // A timed-out line read must not remain pending and consume the
            // next command's response. Tear down the transport; the user can
            // restart the child runtime from the viewport toolbar.
            try
            {
                _writer?.Dispose();
                _reader?.Dispose();
                _pipe?.Dispose();
            }
            catch (IOException) { }
            _writer = null;
            _reader = null;
            _pipe = null;
            Interlocked.Exchange(ref _runtimeWindowHandle, 0);
            return null;
        }
        finally
        {
            _commandGate.Release();
        }
    }

    private static string EncodeField(string value)
    {
        if (value.IndexOfAny(['\t', '\r', '\n']) >= 0)
            throw new ArgumentException("Editor IPC fields cannot contain tabs or newlines.", nameof(value));
        return value;
    }

    private static string? FindEngineExecutable()
    {
        var configured = Environment.GetEnvironmentVariable("REPHOGE_ENGINE_EXE");
        if (!string.IsNullOrWhiteSpace(configured))
            return File.Exists(configured) ? Path.GetFullPath(configured) : null;

        var roots = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        AddAncestors(roots, AppContext.BaseDirectory);
        AddAncestors(roots, Environment.CurrentDirectory);
        var relativeCandidates = new[]
        {
            Path.Combine("build", "Release", "Game3DBase.exe"),
            Path.Combine("build", "Debug", "Game3DBase.exe"),
            Path.Combine("build", "Game3DBase.exe"),
            Path.Combine("Build", "Release", "Game3DBase.exe"),
            Path.Combine("Build", "Game3DBase.exe"),
            Path.Combine("out", "build", "x64-Release", "Game3DBase.exe"),
            "Game3DBase.exe"
        };
        foreach (var root in roots)
        foreach (var relative in relativeCandidates)
        {
            var candidate = Path.Combine(root, relative);
            if (File.Exists(candidate)) return candidate;
        }
        return null;
    }

    private static void AddAncestors(ISet<string> roots, string startingPoint)
    {
        var directory = new DirectoryInfo(Path.GetFullPath(startingPoint));
        for (var depth = 0; directory is not null && depth < 8; depth++, directory = directory.Parent)
            roots.Add(directory.FullName);
    }

    private void SetStatus(string status)
    {
        _status = status;
        StatusChanged?.Invoke(this, EventArgs.Empty);
    }

    public async Task StopAsync(bool sendStop = true)
    {
        if (sendStop && IsConnected)
            await SendAsync("STOP").ConfigureAwait(false);

        var process = _process;
        _process = null;
        Interlocked.Exchange(ref _runtimeWindowHandle, 0);
        try
        {
            _writer?.Dispose();
            _reader?.Dispose();
            _pipe?.Dispose();
        }
        catch (IOException) { }
        _writer = null;
        _reader = null;
        _pipe = null;

        if (process is not null)
        {
            try
            {
                if (!process.HasExited)
                {
                    using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(2));
                    await process.WaitForExitAsync(timeout.Token).ConfigureAwait(false);
                }
            }
            catch (OperationCanceledException)
            {
                try { process.Kill(entireProcessTree: true); } catch (InvalidOperationException) { }
            }
            catch (InvalidOperationException) { }
            process.Dispose();
        }
        SetStatus("RUNTIME STOPPED");
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        StopAsync().GetAwaiter().GetResult();
        _commandGate.Dispose();
    }
}