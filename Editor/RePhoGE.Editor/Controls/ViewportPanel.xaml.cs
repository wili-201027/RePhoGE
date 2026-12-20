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
    private NativeEngineViewportHost? _nativeHost;
    private MainWindowViewModel? _viewModel;
    private bool _startInProgress;
    private bool _isShuttingDown;

    public ViewportPanel()
    {
        InitializeComponent();
        Loaded += ViewportPanel_OnLoaded;
        Unloaded += ViewportPanel_OnUnloaded;
        DataContextChanged += ViewportPanel_OnDataContextChanged;
        _runtime.StatusChanged += Runtime_OnStatusChanged;
    }

    public EngineHostService Runtime => _runtime;

    private void ViewportPanel_OnDataContextChanged(
        object sender,
        DependencyPropertyChangedEventArgs e)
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

    private async void ViewportPanel_OnUnloaded(object sender, RoutedEventArgs e)
    {
        if (_nativeHost is not null)
            await _runtime.StopAsync(sendStop: true);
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
            {
                _ = _runtime.LoadWorldAsync(_viewModel.ScenePath);
            }
            else
            {
                _ = _runtime.UnloadWorldAsync();
            }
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
        {
            _ = _runtime.UnloadWorldAsync();
        }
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
        UpdateRuntimeStatus();
    }

    public async Task StopRuntimeAsync()
    {
        await _runtime.StopAsync(sendStop: true);
        UpdateRuntimeStatus();
    }

    public void FocusViewport()
    {
        _nativeHost?.FocusRuntimeWindow();
    }

    public void ShutdownRuntime()
    {
        _isShuttingDown = true;
        _ = _runtime.StopAsync(sendStop: true);
    }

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
        {
            EmptyState.Visibility = Visibility.Collapsed;
        }
        else if (_nativeHost is null || _nativeHost.HostWindowHandle == IntPtr.Zero)
        {
            EmptyState.Visibility = Visibility.Visible;
            EmptyStateTitle.Text = _viewModel?.HasProject == true
                ? "Starting the native renderer"
                : "Native Vulkan viewport";
            EmptyStateDescription.Text = _viewModel?.HasProject == true
                ? _runtime.Status
                : "Open a project to start the C++ renderer and load its active .world scene.";
        }
    }

    private async void StartRuntime_OnClick(object sender, RoutedEventArgs e) =>
        await StartRuntimeAsync();

    private async void RestartRuntime_OnClick(object sender, RoutedEventArgs e) =>
        await RestartRuntimeAsync();

    private async void StopRuntime_OnClick(object sender, RoutedEventArgs e) =>
        await StopRuntimeAsync();
}
