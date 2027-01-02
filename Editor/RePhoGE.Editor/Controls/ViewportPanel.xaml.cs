using System.ComponentModel;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;
using RePhoGE.Editor.Services;
using RePhoGE.Editor.ViewModels;

namespace RePhoGE.Editor.Controls;

public partial class ViewportPanel : UserControl
{
    private readonly EngineHostService _runtime = new();
    private readonly DispatcherTimer _metricsTimer = new() { Interval = TimeSpan.FromMilliseconds(750) };
    private NativeEngineViewportHost? _nativeHost;
    private MainWindowViewModel? _viewModel;
    private bool _startInProgress;
    private bool _isShuttingDown;
    private bool _metricsInFlight;
    private bool _applyingRemoteState;

    public event EventHandler? DetachRequested;
    public event EventHandler? AttachRequested;
    public bool IsDetached { get; private set; }

    public ViewportPanel()
    {
        InitializeComponent();
        Loaded += ViewportPanel_OnLoaded;
        Unloaded += ViewportPanel_OnUnloaded;
        DataContextChanged += ViewportPanel_OnDataContextChanged;
        _runtime.StatusChanged += Runtime_OnStatusChanged;
        _metricsTimer.Tick += MetricsTimer_OnTick;
    }

    public EngineHostService Runtime => _runtime;

    public void SetDetached(bool detached)
    {
        IsDetached = detached;
        DetachButton.Content = detached ? "↙ DOCK" : "↗ FLOAT";
        DetachButton.ToolTip = detached
            ? "Return the scene viewport to the editor workspace"
            : "Move the scene viewport into a separate window";
    }

    private void ViewportPanel_OnDataContextChanged(
        object sender, DependencyPropertyChangedEventArgs e)
    {
        if (_viewModel is not null)
            _viewModel.PropertyChanged -= ViewModel_OnPropertyChanged;
        _viewModel = e.NewValue as MainWindowViewModel;
        if (_viewModel is not null)
            _viewModel.PropertyChanged += ViewModel_OnPropertyChanged;
        RefreshSceneFromViewModel();
        if (IsLoaded && _viewModel?.HasProject == true)
            _ = StartRuntimeAsync();
    }

    private async void ViewportPanel_OnLoaded(object sender, RoutedEventArgs e)
    {
        _isShuttingDown = false;
        RefreshSceneFromViewModel();
        if (_viewModel?.HasProject == true)
            await StartRuntimeAsync();
    }

    private void ViewportPanel_OnUnloaded(object sender, RoutedEventArgs e)
    {
        // A HwndHost HWND cannot be carried across WPF top-level windows.
        // Remove the old host so DestroyWindowCore parks the live GLFW HWND;
        // ViewportPanel_OnLoaded creates a fresh host which reattaches it.
        _metricsTimer.Stop();
        if (_nativeHost is not null)
        {
            ViewportSurface.Children.Remove(_nativeHost);
            _nativeHost = null;
        }
        RuntimeStatusLabel.Text = _runtime.Status;
    }

    private void ViewModel_OnPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(MainWindowViewModel.HasProject))
        {
            if (_viewModel?.HasProject == true && IsLoaded)
                _ = StartRuntimeAsync();
            else if (_viewModel?.HasProject == false)
                _ = _runtime.StopAsync(sendStop: true);
            return;
        }

        if (e.PropertyName is nameof(MainWindowViewModel.IsSceneOpen) or
            nameof(MainWindowViewModel.ScenePath))
        {
            if (_viewModel?.IsSceneOpen == true &&
                !string.IsNullOrWhiteSpace(_viewModel.ScenePath))
                _ = _runtime.LoadWorldAsync(_viewModel.ScenePath);
            else
                _ = _runtime.UnloadWorldAsync();
        }
        else if (e.PropertyName == nameof(MainWindowViewModel.SelectedObject))
        {
            _ = SelectCurrentObjectAsync();
        }
    }

    private async Task SelectCurrentObjectAsync()
    {
        var name = _viewModel?.SelectedObject?.Name ?? string.Empty;
        if (_runtime.IsConnected)
            await _runtime.SelectObjectAsync(name);
    }

    private void RefreshSceneFromViewModel()
    {
        if (_viewModel?.IsSceneOpen == true &&
            !string.IsNullOrWhiteSpace(_viewModel.ScenePath))
        {
            _ = _runtime.LoadWorldAsync(_viewModel.ScenePath);
            _ = SelectCurrentObjectAsync();
        }
        else
            _ = _runtime.UnloadWorldAsync();
    }

    public async Task StartRuntimeAsync()
    {
        if (_isShuttingDown || _startInProgress || !IsLoaded ||
            _viewModel?.HasProject != true)
            return;
        _startInProgress = true;
        try
        {
            EnsureNativeHost();
            if (_viewModel.IsSceneOpen && !string.IsNullOrWhiteSpace(_viewModel.ScenePath))
                await _runtime.LoadWorldAsync(_viewModel.ScenePath);
            await Dispatcher.InvokeAsync(() => { }, DispatcherPriority.Loaded);
            if (_nativeHost is not null)
                await _nativeHost.StartRuntimeAsync();
            if (_viewModel.IsSceneOpen && !string.IsNullOrWhiteSpace(_viewModel.ScenePath))
                await _runtime.LoadWorldAsync(_viewModel.ScenePath);
            await SelectCurrentObjectAsync();
            if (_runtime.IsConnected)
            {
                await ApplyViewportSettingsAsync();
                _metricsTimer.Start();
                await RefreshRuntimeMetricsAsync();
            }
        }
        finally
        {
            _startInProgress = false;
            UpdateRuntimeStatus();
        }
    }

    public async Task RestartRuntimeAsync()
    {
        EnsureNativeHost();
        await Dispatcher.InvokeAsync(() => { }, DispatcherPriority.Loaded);
        if (_nativeHost is not null)
            await _nativeHost.RestartRuntimeAsync();
        if (_viewModel?.IsSceneOpen == true && !string.IsNullOrWhiteSpace(_viewModel.ScenePath))
            await _runtime.LoadWorldAsync(_viewModel.ScenePath);
        await SelectCurrentObjectAsync();
        if (_runtime.IsConnected)
        {
            await ApplyViewportSettingsAsync();
            _metricsTimer.Start();
            await RefreshRuntimeMetricsAsync();
        }
        UpdateRuntimeStatus();
    }

    public async Task StopRuntimeAsync()
    {
        _metricsTimer.Stop();
        await _runtime.StopAsync(sendStop: true);
        UpdateRuntimeStatus();
    }

    public void FocusViewport() => _nativeHost?.FocusRuntimeWindow();

    public void ShutdownRuntime()
    {
        _isShuttingDown = true;
        _metricsTimer.Stop();
        _ = _runtime.StopAsync(sendStop: true);
    }

    private void ToggleDetach_OnClick(object sender, RoutedEventArgs e)
    {
        if (IsDetached)
            AttachRequested?.Invoke(this, EventArgs.Empty);
        else
            DetachRequested?.Invoke(this, EventArgs.Empty);
    }

    private async Task ApplyViewportSettingsAsync()
    {
        _applyingRemoteState = true;
        try
        {
            await _runtime.SetRenderScaleAsync(Math.Max(0, RenderScaleCombo.SelectedIndex));
            await _runtime.SetTaauDebugModeAsync(Math.Max(0, TaauModeCombo.SelectedIndex));
            await _runtime.SetDebugViewAsync(Math.Max(0, DebugViewCombo.SelectedIndex));
            await _runtime.SetFxaaEnabledAsync(FxaaCheck.IsChecked == true);
            await _runtime.SetFogEnabledAsync(FogCheck.IsChecked == true);
            await _runtime.SetFpsVisibleAsync(FpsCheck.IsChecked == true);
        }
        finally { _applyingRemoteState = false; }
    }

    private async Task RefreshRuntimeMetricsAsync()
    {
        if (_metricsInFlight || !_runtime.IsConnected) return;
        _metricsInFlight = true;
        try
        {
            var metrics = await _runtime.GetMetricsAsync();
            if (metrics is null) return;
            _applyingRemoteState = true;
            RenderScaleCombo.SelectedIndex = metrics.RenderScaleIndex;
            TaauModeCombo.SelectedIndex = metrics.TaauDebugMode;
            FxaaCheck.IsChecked = metrics.FxaaEnabled;
            FogCheck.IsChecked = metrics.FogEnabled;
            FpsCheck.IsChecked = metrics.FpsVisible;
            if (DebugViewCombo.SelectedIndex != 7) DebugViewCombo.SelectedIndex = 7;
            PauseStateLabel.Text = metrics.IsPaused
                ? "PAUSED · RMB CAMERA"
                : metrics.IsPreviewOnly ? "EDIT PREVIEW" : "SIMULATION RUNNING";
            PlayButton.IsEnabled = metrics.IsPaused || metrics.IsPreviewOnly;
            PauseButton.IsEnabled = !metrics.IsPaused;
        }
        finally
        {
            _applyingRemoteState = false;
            _metricsInFlight = false;
        }
    }

    private async void MetricsTimer_OnTick(object? sender, EventArgs e) =>
        await RefreshRuntimeMetricsAsync();

    private void EnsureNativeHost()
    {
        if (_nativeHost is not null) return;
        _nativeHost = new NativeEngineViewportHost(_runtime)
        {
            HorizontalAlignment = HorizontalAlignment.Stretch,
            VerticalAlignment = VerticalAlignment.Stretch,
            Visibility = Visibility.Visible
        };
        ViewportSurface.Children.Insert(0, _nativeHost);
        EmptyState.Visibility = Visibility.Collapsed;
    }

    private void Runtime_OnStatusChanged(object? sender, EventArgs e)
    {
        if (Dispatcher.HasShutdownStarted) return;
        _ = Dispatcher.BeginInvoke(UpdateRuntimeStatus, DispatcherPriority.Background);
    }

    private void UpdateRuntimeStatus()
    {
        if (Dispatcher.HasShutdownStarted) return;
        RuntimeStatusLabel.Text = _runtime.Status;
        if (_runtime.IsConnected)
            EmptyState.Visibility = Visibility.Collapsed;
        else if (_nativeHost is null || _nativeHost.HostWindowHandle == IntPtr.Zero)
        {
            EmptyState.Visibility = Visibility.Visible;
            EmptyStateTitle.Text = _viewModel?.HasProject == true
                ? "Starting the native renderer" : "Native Vulkan viewport";
            EmptyStateDescription.Text = _viewModel?.HasProject == true
                ? _runtime.Status
                : "Open a project to start the C++ renderer and load its active .world scene.";
        }
    }

    private async void StartRuntime_OnClick(object sender, RoutedEventArgs e) =>
        await StartRuntimeAsync();

    private async void Play_OnClick(object sender, RoutedEventArgs e)
    {
        if (await _runtime.PlayAsync())
            await RefreshRuntimeMetricsAsync();
    }

    private async void Pause_OnClick(object sender, RoutedEventArgs e)
    {
        if (await _runtime.SetPausedAsync(true))
            await RefreshRuntimeMetricsAsync();
    }

    private async void RestartRuntime_OnClick(object sender, RoutedEventArgs e) =>
        await RestartRuntimeAsync();

    private async void StopRuntime_OnClick(object sender, RoutedEventArgs e) =>
        await StopRuntimeAsync();

    private async void RenderScale_OnChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_applyingRemoteState && _runtime.IsConnected && RenderScaleCombo.SelectedIndex >= 0)
            await _runtime.SetRenderScaleAsync(RenderScaleCombo.SelectedIndex);
    }

    private async void TaauMode_OnChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_applyingRemoteState && _runtime.IsConnected && TaauModeCombo.SelectedIndex >= 0)
            await _runtime.SetTaauDebugModeAsync(TaauModeCombo.SelectedIndex);
    }

    private async void DebugView_OnChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_applyingRemoteState && _runtime.IsConnected && DebugViewCombo.SelectedIndex >= 0)
            await _runtime.SetDebugViewAsync(DebugViewCombo.SelectedIndex);
    }

    private async void Fxaa_OnChanged(object sender, RoutedEventArgs e)
    {
        if (!_applyingRemoteState && _runtime.IsConnected)
            await _runtime.SetFxaaEnabledAsync(FxaaCheck.IsChecked == true);
    }

    private async void Fog_OnChanged(object sender, RoutedEventArgs e)
    {
        if (!_applyingRemoteState && _runtime.IsConnected)
            await _runtime.SetFogEnabledAsync(FogCheck.IsChecked == true);
    }

    private async void Fps_OnChanged(object sender, RoutedEventArgs e)
    {
        if (!_applyingRemoteState && _runtime.IsConnected)
            await _runtime.SetFpsVisibleAsync(FpsCheck.IsChecked == true);
    }
}
