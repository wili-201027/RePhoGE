using System.Runtime.InteropServices;                                                                
using System.Windows;                                                                                
using System.Windows.Interop;                                                                        
using System.Windows.Media;                                                                          
using RePhoGE.Editor.Services;                                                                       


namespace RePhoGE.Editor.Controls;                                                                   


/// <summary>HwndHost surface into which the native GLFW/Vulkan HWND is parented.</summary>          
public sealed class NativeEngineViewportHost : HwndHost                                              
{
    private const int WS_CHILD = 0x40000000;                                                         
    private const int WS_VISIBLE = 0x10000000;                                                       
    private const int WS_CLIPSIBLINGS = 0x04000000;                                                  
    private const int WS_CLIPCHILDREN = 0x02000000;                                                  
    private const uint SWP_NOZORDER = 0x0004;                                                        
    private const uint SWP_NOACTIVATE = 0x0010;                                                      


    private readonly EngineHostService _runtime;                                                     
    private IntPtr _hostHandle;                                                                      


    public NativeEngineViewportHost(EngineHostService runtime)                                       
    {                                                                                                
        _runtime = runtime;                                                                          
        _runtime.StatusChanged += Runtime_OnStatusChanged;
    }                                                                                                

    protected override HandleRef BuildWindowCore(HandleRef hwndParent)                               
    {                                                                                                
        _hostHandle = CreateWindowEx(                                                                
            0, "STATIC", string.Empty,                                                               
            WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,                               
            0, 0, 1, 1, hwndParent.Handle, IntPtr.Zero, GetModuleHandle(null), IntPtr.Zero);         
        if (_hostHandle == IntPtr.Zero)                                                              
            throw new InvalidOperationException("Could not create the native viewport host window.");
        return new HandleRef(this, _hostHandle);                                                     
    }                                                                                                


    protected override void DestroyWindowCore(HandleRef hwnd)                                        
    {                                                                                                
        _runtime.StatusChanged -= Runtime_OnStatusChanged;                                           
        _runtime.StopAsync(sendStop: true).GetAwaiter().GetResult();                                 
        if (hwnd.Handle != IntPtr.Zero) DestroyWindow(hwnd.Handle);                                  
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
        ResizeRuntimeWindow();                                                                       
    }                                                                                                


    public async Task RestartRuntimeAsync()                                                          
    {                                                                                                
        if (_hostHandle == IntPtr.Zero) return;                                                      
        await _runtime.StopAsync().ConfigureAwait(true);                                             
        await _runtime.StartAsync(_hostHandle).ConfigureAwait(true);                                 
        ResizeRuntimeWindow();                                                                       
    }                                                                                                


    protected override void OnWindowPositionChanged(Rect rcBoundingBox)                              
    {                                                                                                
        base.OnWindowPositionChanged(rcBoundingBox);                                                 
        ResizeRuntimeWindow();                                                                       
    }                                                                                                


    private void Runtime_OnStatusChanged(object? sender, EventArgs e)                                
    {                                                                                                
        if (Dispatcher.CheckAccess()) ResizeRuntimeWindow();                                         
        else Dispatcher.BeginInvoke(new Action(ResizeRuntimeWindow));                                
    }                                                                                                


    private void ResizeRuntimeWindow()                                                               
    {                                                                                                
        var child = _runtime.RuntimeWindowHandle;                                                    
        if (_hostHandle == IntPtr.Zero || child == IntPtr.Zero || !IsWindow(child)) return;          
        var dpi = VisualTreeHelper.GetDpi(this);                                                     
        var width = Math.Max(1, (int)Math.Round(ActualWidth * dpi.DpiScaleX));                       
        var height = Math.Max(1, (int)Math.Round(ActualHeight * dpi.DpiScaleY));                     
        SetWindowPos(child, IntPtr.Zero, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);        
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


    [DllImport("user32.dll")]                                                                        
    private static extern bool IsWindow(IntPtr hwnd);                                                


    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool SetForegroundWindow(IntPtr hwnd);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool SetForegroundWindow(IntPtr hwnd);
    
    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr SetFocus(IntPtr hwnd);
    
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]                                           
    private static extern IntPtr GetModuleHandle(string? moduleName);                                
}
