using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Media;
using RePhoGE.Editor.Services;

namespace RePhoGE.Editor.Controls;

/// <summary>
/// Hosts the native GLFW/Vulkan HWND. The native process is owned by
/// EngineHostService, not by this temporary WPF HWND, so the viewport can move
/// between WPF windows without restarting GLFW, Vulkan, or editor IPC.
/// </summary>
public sealed class NativeEngineViewportHost : HwndHost
{
    private const int WS_CHILD = 0x40000000;
    private const int WS_VISIBLE = 0x10000000;
    private const int WS_CLIPSIBLINGS = 0x04000000;
    private const int WS_CLIPCHILDREN = 0x02000000;
    private const int WS_POPUP = unchecked((int)0x80000000);
    private const int GWL_STYLE = -16;

    private const uint SWP_NOZORDER = 0x0004;
    private const uint SWP_NOACTIVATE = 0x0010;
    private const uint SWP_FRAMECHANGED = 0x0020;
    private const uint SWP_SHOWWINDOW = 0x0040;
    private const uint SWP_HIDEWINDOW = 0x0080;

    private readonly EngineHostService _runtime;
    private IntPtr _hostHandle;
    private bool _subscribedToRuntime;

    public NativeEngineViewportHost(EngineHostService runtime)
    {
        _runtime = runtime ?? throw new ArgumentNullException(nameof(runtime));
    }

    protected override HandleRef BuildWindowCore(HandleRef hwndParent)
    {
        SubscribeToRuntime();
        _hostHandle = CreateWindowEx(
            0, "STATIC", string.Empty,
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
            0, 0, 1, 1, hwndParent.Handle, IntPtr.Zero, GetModuleHandle(null), IntPtr.Zero);
        if (_hostHandle == IntPtr.Zero)
        {
            UnsubscribeFromRuntime();
            throw new Win32Exception(
                Marshal.GetLastPInvokeError(),
                "Could not create the native viewport host window.");
        }

        try
        {
            AttachRuntimeWindow();
        }
        catch
        {
            DestroyWindow(_hostHandle);
            _hostHandle = IntPtr.Zero;
            UnsubscribeFromRuntime();
            throw;
        }

        return new HandleRef(this, _hostHandle);
    }

    protected override void DestroyWindowCore(HandleRef hwnd)
    {
        UnsubscribeFromRuntime();
        ParkRuntimeWindow();
        if (hwnd.Handle != IntPtr.Zero)
            DestroyWindow(hwnd.Handle);
        _hostHandle = IntPtr.Zero;
    }

    public IntPtr HostWindowHandle => _hostHandle;

    /// <summary>Moves keyboard focus into the embedded native renderer.</summary>
    public void FocusRuntimeWindow()
    {
        var child = _runtime.RuntimeWindowHandle;
        if (child == IntPtr.Zero || !IsWindow(child))
            return;

        SetForegroundWindow(child);
        SetFocus(child);
    }

    public async Task StartRuntimeAsync()
    {
        if (_hostHandle == IntPtr.Zero) return;
        await _runtime.StartAsync(_hostHandle).ConfigureAwait(true);
        AttachRuntimeWindow();
        ResizeRuntimeWindow();
    }

    public async Task RestartRuntimeAsync()
    {
        if (_hostHandle == IntPtr.Zero) return;
        await _runtime.StopAsync().ConfigureAwait(true);
        await _runtime.StartAsync(_hostHandle).ConfigureAwait(true);
        AttachRuntimeWindow();
        ResizeRuntimeWindow();
    }

    /// <summary>
    /// Attaches the existing GLFW window to this HwndHost. It does not create
    /// another process or Vulkan device.
    /// </summary>
    public void AttachRuntimeWindow()
    {
        var child = _runtime.RuntimeWindowHandle;
        if (_hostHandle == IntPtr.Zero || child == IntPtr.Zero || !IsWindow(child))
            return;

        SetRuntimeWindowStyle(child, asChild: true);
        ReparentWindow(child, _hostHandle);
        ResizeRuntimeWindow();
    }

    protected override void OnWindowPositionChanged(Rect rcBoundingBox)
    {
        base.OnWindowPositionChanged(rcBoundingBox);
        ResizeRuntimeWindow();
    }

    private void ParkRuntimeWindow()
    {
        var child = _runtime.RuntimeWindowHandle;
        if (child == IntPtr.Zero || !IsWindow(child))
            return;

        // HwndHost destroys its parent HWND during visual-tree teardown. First
        // turn the renderer into a hidden top-level window so it survives that
        // teardown; the next HwndHost attaches the exact same HWND again.
        SetRuntimeWindowStyle(child, asChild: false);
        ReparentWindow(child, IntPtr.Zero);
        SetWindowPosition(
            child, 0, 0, 1, 1,
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_HIDEWINDOW);
    }

    private void SubscribeToRuntime()
    {
        if (_subscribedToRuntime) return;
        _runtime.StatusChanged += Runtime_OnStatusChanged;
        _subscribedToRuntime = true;
    }

    private void UnsubscribeFromRuntime()
    {
        if (!_subscribedToRuntime) return;
        _runtime.StatusChanged -= Runtime_OnStatusChanged;
        _subscribedToRuntime = false;
    }

    private void Runtime_OnStatusChanged(object? sender, EventArgs e)
    {
        if (Dispatcher.HasShutdownStarted) return;
        if (Dispatcher.CheckAccess())
            ResizeRuntimeWindow();
        else
            Dispatcher.BeginInvoke(new Action(ResizeRuntimeWindow));
    }

    private void ResizeRuntimeWindow()
    {
        var child = _runtime.RuntimeWindowHandle;
        if (_hostHandle == IntPtr.Zero || child == IntPtr.Zero || !IsWindow(child))
            return;

        var dpi = VisualTreeHelper.GetDpi(this);
        var width = Math.Max(1, (int)Math.Round(ActualWidth * dpi.DpiScaleX));
        var height = Math.Max(1, (int)Math.Round(ActualHeight * dpi.DpiScaleY));
        SetWindowPosition(
            child, 0, 0, width, height,
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }

    private static void SetRuntimeWindowStyle(IntPtr window, bool asChild)
    {
        Marshal.SetLastPInvokeError(0);
        var current = GetWindowLongPtr(window, GWL_STYLE);
        var error = Marshal.GetLastPInvokeError();
        if (current == IntPtr.Zero && error != 0)
            throw new Win32Exception(error, "Could not read the native viewport window style.");

        long style = current.ToInt64();
        if (asChild)
        {
            style &= ~((long)WS_POPUP);
            style |= WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
        }
        else
        {
            style &= ~((long)WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
            style |= WS_POPUP;
        }

        Marshal.SetLastPInvokeError(0);
        SetWindowLongPtr(window, GWL_STYLE, new IntPtr(style));
        error = Marshal.GetLastPInvokeError();
        if (error != 0)
            throw new Win32Exception(error, "Could not update the native viewport window style.");
    }

    private static void ReparentWindow(IntPtr child, IntPtr parent)
    {
        Marshal.SetLastPInvokeError(0);
        SetParent(child, parent);
        var error = Marshal.GetLastPInvokeError();
        if (error != 0)
            throw new Win32Exception(error, "Could not reparent the native Vulkan viewport.");
    }

    private static void SetWindowPosition(
        IntPtr window, int x, int y, int width, int height, uint flags)
    {
        if (!SetWindowPos(window, IntPtr.Zero, x, y, width, height, flags))
            throw new Win32Exception(
                Marshal.GetLastPInvokeError(),
                "Could not resize the native Vulkan viewport.");
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr CreateWindowEx(
        int exStyle, string className, string windowName, int style,
        int x, int y, int width, int height, IntPtr parent, IntPtr menu,
        IntPtr instance, IntPtr parameter);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool DestroyWindow(IntPtr hwnd);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool SetWindowPos(
        IntPtr hwnd, IntPtr insertAfter, int x, int y, int width, int height, uint flags);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr SetParent(IntPtr child, IntPtr newParent);

    [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW", SetLastError = true)]
    private static extern IntPtr GetWindowLongPtr(IntPtr hwnd, int index);

    [DllImport("user32.dll", EntryPoint = "SetWindowLongPtrW", SetLastError = true)]
    private static extern IntPtr SetWindowLongPtr(IntPtr hwnd, int index, IntPtr value);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool IsWindow(IntPtr hwnd);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool SetForegroundWindow(IntPtr hwnd);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr SetFocus(IntPtr hwnd);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr GetModuleHandle(string? moduleName);
}
