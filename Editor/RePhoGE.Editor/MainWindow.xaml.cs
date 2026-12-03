using System.Windows;
using System.Windows.Input;
using Microsoft.Win32;
using RePhoGE.Editor.ViewModels;

namespace RePhoGE.Editor;

public partial class MainWindow : Window
{
    public MainWindow()
    {
        InitializeComponent();
        DataContext = new MainWindowViewModel();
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

    private void Minimize_OnClick(object sender, RoutedEventArgs e) =>
        WindowState = WindowState.Minimized;

    private void Maximize_OnClick(object sender, RoutedEventArgs e) =>
        WindowState = WindowState == WindowState.Maximized
            ? WindowState.Normal
            : WindowState.Maximized;

    private void Close_OnClick(object sender, RoutedEventArgs e) => Close();
}
