using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.Wpf;
using RePhoGE.Editor.Services;
using System.IO;
using System.Security.Cryptography;
using System.Net.Sockets;
using System.Text.Json;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace RePhoGE.Editor.Controls;

public partial class WidgetHostWindow : Window
{
    private sealed class WidgetSession
    {
        public required string Id { get; init; }
        public required WebView2 Browser { get; init; }
        public required Window SurfaceWindow { get; init; }
        public bool Ready { get; set; }
        public bool Visible { get; set; } = true;
        public bool Capturing { get; set; }
        public long Revision { get; set; }
        public int Width { get; set; } = 1280;
        public int Height { get; set; } = 720;
        public byte[]? LastFrameHash { get; set; }
    }

    private readonly Dictionary<string, WidgetSession> _widgets = new(StringComparer.Ordinal);
    private readonly DispatcherTimer _captureTimer = new() { Interval = TimeSpan.FromMilliseconds(100) };
    private CancellationTokenSource? _lifetime;
    private RuntimeBridgeClient? _bridge;
    private bool _closing;

    public WidgetHostWindow()
    {
        InitializeComponent();
        _captureTimer.Tick += CaptureTimer_OnTick;
    }

    private void Window_OnLoaded(object sender, RoutedEventArgs e)
    {
        _lifetime = new CancellationTokenSource();
        _captureTimer.Start();
        _ = ConnectLoopAsync(_lifetime.Token);
    }

    private async Task ConnectLoopAsync(CancellationToken token)
    {
        while (!token.IsCancellationRequested && !_closing)
        {
            var client = new RuntimeBridgeClient("widget-host");
            client.MessageReceived += Bridge_OnMessageReceived;
            try
            {
                await client.ConnectToLatestAsync(token);
                _bridge = client;
                StatusText.Text = "Connected to the RePhoGE runtime. Waiting for widget commands.";
                await client.SendAsync(new { type = "widget-host.ready", protocol = 1 }, token);
                return;
            }
            catch (Exception exception) when (
                exception is IOException or SocketException or UnauthorizedAccessException or InvalidDataException)
            {
                client.MessageReceived -= Bridge_OnMessageReceived;
                await client.DisposeAsync();
                StatusText.Text = "Waiting for runtime: " + exception.Message;
                await Task.Delay(1000, token);
            }
        }
    }

    private void Bridge_OnMessageReceived(JsonElement message)
    {
        if (_closing) return;
        _ = Dispatcher.BeginInvoke(() => HandleCommand(message));
    }

    private async void HandleCommand(JsonElement message)
    {
        if (_closing || _bridge is null) return;
        try
        {
            var type = ReadString(message, "type");
            switch (type)
            {
                case "widget.create": await CreateWidgetAsync(message); break;
                case "widget.destroy": DestroyWidget(ReadString(message, "widgetId")); break;
                case "widget.bounds": SetBounds(message); break;
                case "widget.visible": SetVisible(message); break;
                case "widget.binding": await SetBindingAsync(message); break;
                case "widget.event": await DispatchEventAsync(message); break;
                case "widget-host.ping":
                    await _bridge.SendAsync(new { type = "widget-host.pong" });
                    break;
                case "widget-host.shutdown":
                    Close();
                    break;
            }
        }
        catch (Exception exception)
        {
            StatusText.Text = "Widget command failed: " + exception.Message;
        }
    }

    private async Task CreateWidgetAsync(JsonElement message)
    {
        var id = ReadString(message, "widgetId");
        DestroyWidget(id);

        var browser = new WebView2 { Width = 1280, Height = 720 };
        var surfaceWindow = new Window
        {
            Title = "RePhoGE Widget Surface",
            Width = 1280,
            Height = 720,
            Left = -20000,
            Top = -20000,
            ShowInTaskbar = false,
            WindowStyle = WindowStyle.None,
            ResizeMode = ResizeMode.NoResize,
            Opacity = 0.01,
            ShowActivated = false,
            Content = browser
        };
        var session = new WidgetSession
        {
            Id = id,
            Browser = browser,
            SurfaceWindow = surfaceWindow
        };
        _widgets.Add(id, session);
        surfaceWindow.Show();

        await browser.EnsureCoreWebView2Async();
        browser.CoreWebView2.Settings.AreDefaultContextMenusEnabled = false;
        browser.CoreWebView2.Settings.IsStatusBarEnabled = false;
        browser.CoreWebView2.Settings.AreDevToolsEnabled = true;

        await browser.CoreWebView2.AddScriptToExecuteOnDocumentCreatedAsync(
            @"window.RePhoGE = window.RePhoGE || {};
              window.RePhoGE.bindings = window.RePhoGE.bindings || {};
              window.RePhoGE.updateBinding = (name, value) => {
                window.RePhoGE.bindings[name] = value;
                window.dispatchEvent(new CustomEvent('rephoge:binding', {detail:{name, value}}));
              };
              window.RePhoGE.dispatch = (name, payload) =>
                window.dispatchEvent(new CustomEvent(name, {detail:payload}));");

        browser.NavigationCompleted += (_, args) =>
        {
            session.Ready = args.IsSuccess;
            if (!args.IsSuccess)
                StatusText.Text = $"Widget {id} navigation failed: {args.WebErrorStatus}";
        };
        var html = ReadString(message, "html");
        var css = ReadString(message, "css").Replace("</style", "<\\/style", StringComparison.OrdinalIgnoreCase);
        var js = ReadString(message, "javascript").Replace("</script", "<\\/script", StringComparison.OrdinalIgnoreCase);
        var document = "<!doctype html><html><head><meta charset=\"utf-8\">" +
            "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">" +
            "<style>html,body{margin:0;width:100%;height:100%;overflow:hidden;}*" +
            "{box-sizing:border-box;}" + css + "</style></head><body>" +
            html + "<script>" + js + "</script></body></html>";
        browser.NavigateToString(document);
        UpdateWidgetCount();
    }

    private void DestroyWidget(string id)
    {
        if (!_widgets.Remove(id, out var session)) return;
        session.SurfaceWindow.Close();
        UpdateWidgetCount();
    }

    private void SetBounds(JsonElement message)
    {
        var session = Find(message);
        if (session is null) return;
        var width = Math.Clamp(ReadDouble(message, "width"), 1, 1920);
        var height = Math.Clamp(ReadDouble(message, "height"), 1, 1080);
        var pixelWidth = (int)Math.Ceiling(width);
        var pixelHeight = (int)Math.Ceiling(height);
        if (pixelWidth != session.Width || pixelHeight != session.Height)
            session.LastFrameHash = null;
        session.Width = pixelWidth;
        session.Height = pixelHeight;
        session.Browser.Width = width;
        session.Browser.Height = height;
        session.SurfaceWindow.Width = width;
        session.SurfaceWindow.Height = height;
    }

    private void SetVisible(JsonElement message)
    {
        var session = Find(message);
        if (session is null) return;
        session.Visible = message.TryGetProperty("visible", out var visible) && visible.GetBoolean();
        session.SurfaceWindow.Opacity = session.Visible ? 0.01 : 0.0;
    }

    private async Task SetBindingAsync(JsonElement message)
    {
        var session = Find(message);
        if (session is null || !session.Ready) return;
        var name = JsonSerializer.Serialize(ReadString(message, "name"));
        var rawValue = ReadString(message, "value");
        using var valueDocument = JsonDocument.Parse(rawValue);
        var value = JsonSerializer.Serialize(valueDocument.RootElement);
        await session.Browser.CoreWebView2.ExecuteScriptAsync(
            $"window.RePhoGE?.updateBinding({name}, {value});");
    }

    private async Task DispatchEventAsync(JsonElement message)
    {
        var session = Find(message);
        if (session is null || !session.Ready) return;
        var name = JsonSerializer.Serialize(ReadString(message, "name"));
        var rawPayload = ReadString(message, "payload");
        using var payloadDocument = JsonDocument.Parse(rawPayload);
        var payload = JsonSerializer.Serialize(payloadDocument.RootElement);
        await session.Browser.CoreWebView2.ExecuteScriptAsync(
            $"window.RePhoGE?.dispatch({name}, {payload});");
    }

    private WidgetSession? Find(JsonElement message)
    {
        var id = ReadString(message, "widgetId");
        return _widgets.TryGetValue(id, out var session) ? session : null;
    }

    private async void CaptureTimer_OnTick(object? sender, EventArgs e)
    {
        if (_bridge is null || !_bridge.IsConnected) return;
        foreach (var session in _widgets.Values.ToArray())
        {
            if (!session.Ready || !session.Visible || session.Capturing) continue;
            session.Capturing = true;
            try { await CaptureAndSendAsync(session); }
            catch (Exception exception) when (
                exception is IOException or InvalidOperationException or UnauthorizedAccessException)
            {
                StatusText.Text = "Widget capture failed: " + exception.Message;
            }
            finally { session.Capturing = false; }
        }
    }

    private async Task CaptureAndSendAsync(WidgetSession session)
    {
        await using var png = new MemoryStream();
        await session.Browser.CoreWebView2.CapturePreviewAsync(
            CoreWebView2CapturePreviewImageFormat.Png, png);
        png.Position = 0;
        var decoder = new PngBitmapDecoder(
            png, BitmapCreateOptions.PreservePixelFormat, BitmapCacheOption.OnLoad);
        var source = decoder.Frames[0];
        if (source.PixelWidth != session.Width || source.PixelHeight != session.Height)
            return;
        var converted = new FormatConvertedBitmap(source, PixelFormats.Bgra32, null, 0);
        var stride = checked(source.PixelWidth * 4);
        var bgra = new byte[checked(stride * source.PixelHeight)];
        converted.CopyPixels(bgra, stride, 0);
        for (var i = 0; i < bgra.Length; i += 4)
            (bgra[i], bgra[i + 2]) = (bgra[i + 2], bgra[i]);

        // Static widgets should not resend identical full-resolution RGBA
        // frames. The hash is committed only after the bridge accepts the frame,
        // so a transient send failure is retried on the next capture tick.
        var frameHash = SHA256.HashData(bgra);
        if (session.LastFrameHash is { } previousHash &&
            previousHash.AsSpan().SequenceEqual(frameHash))
            return;

        var nextRevision = session.Revision + 1;
        await _bridge!.SendAsync(new
        {
            type = "widget.frame",
            widgetId = session.Id,
            width = source.PixelWidth,
            height = source.PixelHeight,
            revision = nextRevision,
            rgbaBase64 = Convert.ToBase64String(bgra)
        });
        session.Revision = nextRevision;
        session.LastFrameHash = frameHash;
    }

    private void UpdateWidgetCount() =>
        WidgetCountText.Text = $"{_widgets.Count} widget(s)";

    private static string ReadString(JsonElement message, string name) =>
        message.TryGetProperty(name, out var value) ? value.GetString() ?? "" : "";

    private static double ReadDouble(JsonElement message, string name) =>
        message.TryGetProperty(name, out var value) && value.TryGetDouble(out var number)
            ? number : 0.0;

    private async void Window_OnClosing(object? sender, System.ComponentModel.CancelEventArgs e)
    {
        _closing = true;
        _captureTimer.Stop();
        _lifetime?.Cancel();
        foreach (var id in _widgets.Keys.ToArray()) DestroyWidget(id);
        if (_bridge is not null)
        {
            _bridge.MessageReceived -= Bridge_OnMessageReceived;
            await _bridge.DisposeAsync();
            _bridge = null;
        }
        _lifetime?.Dispose();
    }
}