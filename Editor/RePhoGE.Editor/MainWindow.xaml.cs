using System.Collections.Generic;
using System.IO;
using System.Windows;
using System.Windows.Input;
using Microsoft.Win32;
using RePhoGE.Editor.Controls;
using RePhoGE.Editor.Models;
using RePhoGE.Editor.Services;
using RePhoGE.Editor.ViewModels;

namespace RePhoGE.Editor;

public partial class MainWindow : Window
{
    private readonly Dictionary<string, Window> _assetWindows = new(StringComparer.OrdinalIgnoreCase);

    public MainWindow()
    {
        InitializeComponent();
        var viewModel = new MainWindowViewModel();
        viewModel.AssetOpenRequested += OpenAssetWindow;
        DataContext = viewModel;
    }

    public void OpenProjectFile()
    {
        var dialog = new OpenFileDialog
        {
            Title = "Open a RePhoGE project",
            Filter =
                $"RePhoGE project (*{RePhoGE.Editor.Services.ProjectFileService.ManifestSuffix})|" +
                $"*{RePhoGE.Editor.Services.ProjectFileService.ManifestSuffix}",
            DefaultExt = RePhoGE.Editor.Services.ProjectFileService.ManifestSuffix,
            CheckFileExists = true,
            Multiselect = false,
            InitialDirectory = Environment.CurrentDirectory,
        };

        if (dialog.ShowDialog(this) == true && DataContext is MainWindowViewModel viewModel)
        {
            if (!viewModel.OpenProject(dialog.FileName))
            {
                MessageBox.Show(
                    this,
                    viewModel.Status,
                    "Invalid RePhoGE project",
                    MessageBoxButton.OK,
                    MessageBoxImage.Error);
            }
        }
    }

    private void TitleBar_OnMouseLeftButtonDown(object sender, MouseButtonEventArgs e)
    {
        if (e.ClickCount == 2)
        {
            WindowState = WindowState == WindowState.Maximized
                ? WindowState.Normal
                : WindowState.Maximized;
            return;
        }

        if (e.ButtonState == MouseButtonState.Pressed)
        {
            DragMove();
        }
    }

    private void Window_OnPreviewKeyDown(object sender, KeyEventArgs e)
    {
        if (DataContext is MainWindowViewModel viewModel &&
            Keyboard.Modifiers == ModifierKeys.Control &&
            e.Key == Key.S)
        {
            if (viewModel.SaveCommand.CanExecute(null))
            {
                viewModel.SaveCommand.Execute(null);
            }

            e.Handled = true;
        }
    }

    private void OpenProject_OnClick(object sender, RoutedEventArgs e) => OpenProjectFile();

    private void OpenAssetWindow(AssetEntry asset)
    {
        if (_assetWindows.TryGetValue(asset.FullPath, out var existing))
        {
            existing.Activate();
            return;
        }

        try
        {
            var extension = Path.GetExtension(asset.FullPath).ToLowerInvariant();
            Window? window = extension switch
            {
                ".mp3" => new AudioPreviewWindow(asset.FullPath),
                ".character" or ".enum" or ".struct" or ".vfx" or ".widget" =>
                    new TypedAssetEditorWindow(asset.FullPath),
                ".md" or ".txt" or ".json" or ".cs" or ".glsl" or ".vert" or ".frag" or
                    ".comp" or ".mat" or ".anim" => new TextAssetEditorWindow(asset.FullPath),
                _ => null
            };

            if (window is null)
            {
                if (DataContext is MainWindowViewModel viewModel)
                {
                    viewModel.AddLog("INFO", $"No editor is available for {asset.Kind}.", "#59D7E8");
                }

                return;
            }

            window.Owner = this;
            _assetWindows.Add(asset.FullPath, window);
            window.Closed += (_, _) => _assetWindows.Remove(asset.FullPath);
            window.Show();
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or InvalidDataException or ArgumentException)
        {
            MessageBox.Show(
                this,
                $"Could not open {asset.Name}: {exception.Message}",
                "Asset open failed",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
    }

    private void Minimize_OnClick(object sender, RoutedEventArgs e) =>
        WindowState = WindowState.Minimized;

    private void Maximize_OnClick(object sender, RoutedEventArgs e) =>
        WindowState = WindowState == WindowState.Maximized
            ? WindowState.Normal
            : WindowState.Maximized;

    private void Close_OnClick(object sender, RoutedEventArgs e) => Close();
}
