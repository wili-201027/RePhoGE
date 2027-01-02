using System.Collections.Specialized;
using System.ComponentModel;
using System.IO;
using System.Windows.Controls;
using System.Windows.Data;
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
    private readonly Dictionary<AssetDocument, TabItem> _documentTabs = [];
    private Window? _floatingSceneWindow;
    private bool _isMainWindowClosing;

    public MainWindow()
    {
        InitializeComponent();
        var workArea = SystemParameters.WorkArea;
        MaxWidth = workArea.Width;
        MaxHeight = workArea.Height;
        Width = Math.Min(Width, workArea.Width);
        Height = Math.Min(Height, workArea.Height);
        MinWidth = Math.Min(MinWidth, Width);
        MinHeight = Math.Min(MinHeight, Height);
        var viewModel = new MainWindowViewModel();
        DataContext = viewModel;
        viewModel.OpenDocuments.CollectionChanged += OpenDocuments_OnCollectionChanged;
        viewModel.PropertyChanged += ViewModel_OnPropertyChanged;
        WorkspaceTabs.SelectionChanged += WorkspaceTabs_OnSelectionChanged;
        SceneViewport.DetachRequested += SceneViewport_DetachRequested;
        SceneViewport.AttachRequested += SceneViewport_AttachRequested;
        Closing += MainWindow_OnClosing;
        Closed += (_, _) => SceneViewport.ShutdownRuntime();
    }

    private void MainWindow_OnClosing(object? sender, CancelEventArgs e) =>
        _isMainWindowClosing = true;

    private void SceneViewport_DetachRequested(object? sender, EventArgs e) =>
        DetachSceneViewport();

    private void SceneViewport_AttachRequested(object? sender, EventArgs e) =>
        DockSceneViewport();

    private void DetachSceneViewport()
    {
        if (_floatingSceneWindow is not null)
        {
            _floatingSceneWindow.Activate();
            return;
        }

        SceneTab.Content = null;
        var window = new Window
        {
            Title = "RePhoGE — Scene Viewport",
            Width = 1280,
            Height = 820,
            MinWidth = 720,
            MinHeight = 480,
            Owner = this,
            DataContext = DataContext,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Content = SceneViewport
        };
        window.Closing += FloatingSceneWindow_OnClosing;
        _floatingSceneWindow = window;
        SceneViewport.SetDetached(true);
        window.Show();
    }

    private void FloatingSceneWindow_OnClosing(object? sender, CancelEventArgs e)
    {
        if (_isMainWindowClosing) return;
        e.Cancel = true;
        // Avoid moving an HwndHost while WPF is still processing its Closing event.
        Dispatcher.BeginInvoke(new Action(DockSceneViewport));
    }

    private void DockSceneViewport()
    {
        var window = _floatingSceneWindow;
        if (window is null) return;

        _floatingSceneWindow = null;
        window.Closing -= FloatingSceneWindow_OnClosing;
        window.Content = null;
        SceneTab.Content = SceneViewport;
        SceneViewport.SetDetached(false);
        WorkspaceTabs.SelectedItem = SceneTab;
        window.Close();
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

    private void OpenDocuments_OnCollectionChanged(
        object? sender,
        NotifyCollectionChangedEventArgs e)
    {
        if (e.OldItems is not null)
        {
            foreach (AssetDocument document in e.OldItems)
            {
                if (_documentTabs.Remove(document, out var tab))
                {
                    WorkspaceTabs.Items.Remove(tab);
                }
            }
        }

        if (e.NewItems is not null)
        {
            foreach (AssetDocument document in e.NewItems)
            {
                var tab = CreateDocumentTab(document);
                _documentTabs.Add(document, tab);
                WorkspaceTabs.Items.Add(tab);
                WorkspaceTabs.SelectedItem = tab;
            }
        }
    }

    private TabItem CreateDocumentTab(AssetDocument document)
    {
        var title = new TextBlock();
        title.SetBinding(TextBlock.TextProperty, new Binding(nameof(AssetDocument.TabTitle)));
        var closeButton = new Button
        {
            Content = "×",
            Style = (Style)Application.Current.FindResource("TabCloseButton"),
            Tag = document,
            ToolTip = "Close document"
        };
        closeButton.Click += (_, _) =>
        {
            RequestCloseDocument(document);
        };
        var header = new StackPanel
        {
            Orientation = Orientation.Horizontal
        };
        header.Children.Add(title);
        header.Children.Add(closeButton);

        var tab = new TabItem
        {
            DataContext = document,
            Header = header,
            Content = CreateDocumentEditor(document)
        };
        var openWindow = new MenuItem { Header = "Open in separate window" };
        openWindow.Click += (_, _) => OpenDocumentWindow(document);
        var closeTab = new MenuItem { Header = "Close tab" };
        closeTab.Click += (_, _) =>
        {
            RequestCloseDocument(document);
        };
        tab.ContextMenu = new ContextMenu();
        tab.ContextMenu.Items.Add(openWindow);
        tab.ContextMenu.Items.Add(closeTab);
        return tab;
    }

    private static FrameworkElement CreateDocumentEditor(AssetDocument document)
    {
        if (document.Material is not null)
        {
            return new MaterialEditorControl { DataContext = document };
        }

        var editor = new TextBox
        {
            Style = (Style)Application.Current.FindResource("CodeEditorTextBox"),
            AcceptsReturn = true,
            AcceptsTab = true,
            IsReadOnly = document.IsReadOnly,
            FontFamily = new System.Windows.Media.FontFamily("Consolas"),
            FontSize = 12,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            TextWrapping = TextWrapping.NoWrap
        };
        editor.SetBinding(
            TextBox.TextProperty,
            new Binding(nameof(AssetDocument.Text))
            {
                Mode = BindingMode.TwoWay,
                UpdateSourceTrigger = UpdateSourceTrigger.PropertyChanged
            });
        editor.DataContext = document;
        return editor;
    }

    private void OpenDocumentWindow(AssetDocument document)
    {
        var window = new Window
        {
            Title = document.Title,
            Width = 900,
            Height = 650,
            Owner = this,
            Content = CreateDocumentEditor(document)
        };
        window.PreviewKeyDown += (_, e) =>
        {
            if (Keyboard.Modifiers == ModifierKeys.Control && e.Key == Key.S &&
                DataContext is MainWindowViewModel viewModel)
            {
                viewModel.SaveAssetDocumentCommand.Execute(document);
                e.Handled = true;
            }
        };
        window.Show();
    }

    private void RequestCloseDocument(AssetDocument document)
    {
        if (DataContext is not MainWindowViewModel viewModel)
        {
            return;
        }

        if (document.IsDirty)
        {
            var result = MessageBox.Show(
                this,
                $"Save changes to {document.Title} before closing?",
                "Unsaved asset",
                MessageBoxButton.YesNoCancel,
                MessageBoxImage.Warning);
            if (result == MessageBoxResult.Cancel)
            {
                return;
            }

            if (result == MessageBoxResult.Yes)
            {
                viewModel.SaveAssetDocumentCommand.Execute(document);
                if (document.IsDirty)
                {
                    return;
                }
            }
        }

        viewModel.CloseDocumentCommand.Execute(document);
    }

    private void WorkspaceTabs_OnSelectionChanged(
        object sender,
        SelectionChangedEventArgs e)
    {
        if (!ReferenceEquals(e.Source, WorkspaceTabs) ||
            DataContext is not MainWindowViewModel viewModel)
        {
            return;
        }

        viewModel.SelectedDocument =
            (WorkspaceTabs.SelectedItem as TabItem)?.DataContext as AssetDocument;
    }

    private void ViewModel_OnPropertyChanged(
        object? sender,
        System.ComponentModel.PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(MainWindowViewModel.SelectedDocument) &&
            sender is MainWindowViewModel viewModel)
        {
            if (viewModel.SelectedDocument is null)
            {
                WorkspaceTabs.SelectedIndex = 0;
            }
            else if (_documentTabs.TryGetValue(viewModel.SelectedDocument, out var tab))
            {
                WorkspaceTabs.SelectedItem = tab;
            }
        }
    }

    private void OpenProject_OnClick(object sender, RoutedEventArgs e) => OpenProjectFile();

    private void OpenScriptingBridge_OnClick(object sender, RoutedEventArgs e) =>
        new ScriptingBridgeWindow { Owner = this }.Show();

    private void OpenWidgetDesigner_OnClick(object sender, RoutedEventArgs e) =>
        new WidgetDesignerWindow { Owner = this }.Show();

    private void OpenProjectMenu_OnClick(object sender, RoutedEventArgs e) =>
        OpenProjectFile();

    private void CreateProjectMenu_OnClick(object sender, RoutedEventArgs e) =>
        CreateProject();

    private async void StartEngine_OnClick(object sender, RoutedEventArgs e) =>
        await SceneViewport.StartRuntimeAsync();

    private async void RestartEngine_OnClick(object sender, RoutedEventArgs e) =>
        await SceneViewport.RestartRuntimeAsync();

    private async void StopEngine_OnClick(object sender, RoutedEventArgs e) =>
        await SceneViewport.StopRuntimeAsync();

    private void OpenVisualScripting_OnClick(object sender, RoutedEventArgs e) =>
        new VisualScriptEditorWindow(SceneViewport.Runtime) { Owner = this }.Show();

    private void FocusViewport_OnClick(object sender, RoutedEventArgs e)
    {
        if (_floatingSceneWindow is not null)
        {
            _floatingSceneWindow.Activate();
            SceneViewport.FocusViewport();
            return;
        }

        WorkspaceTabs.SelectedIndex = 0;
        SceneViewport.FocusViewport();
    }

    private void ShowOutputLog_OnClick(object sender, RoutedEventArgs e) =>
        OutputTabs.SelectedIndex = 1;

    private void ShowProjectContent_OnClick(object sender, RoutedEventArgs e) =>
        OutputTabs.SelectedIndex = 0;

    private void About_OnClick(object sender, RoutedEventArgs e) =>
        MessageBox.Show(this,
            "RePhoGE\nC++ simulation and Vulkan renderer with the WPF editor runtime.",
            "About RePhoGE", MessageBoxButton.OK, MessageBoxImage.Information);

    public void CreateProject()
    {
        if (DataContext is not MainWindowViewModel viewModel)
        {
            return;
        }

        if (viewModel.HasPendingEdits)
        {
            MessageBox.Show(
                this,
                "Save or close unsaved documents before creating and opening another project.",
                "Unsaved changes",
                MessageBoxButton.OK,
                MessageBoxImage.Warning);
            return;
        }

        var dialog = new CreateProjectDialog { Owner = this };
        if (dialog.ShowDialog() != true)
        {
            return;
        }

        try
        {
            var project = new ProjectFileService().CreateProject(
                dialog.ParentDirectory,
                dialog.ProjectName);
            if (!viewModel.OpenProject(project.ManifestPath))
            {
                MessageBox.Show(
                    this,
                    viewModel.Status,
                    "Could not open the new project",
                    MessageBoxButton.OK,
                    MessageBoxImage.Error);
            }
        }
        catch (Exception exception) when (
            exception is IOException or InvalidDataException or UnauthorizedAccessException or ArgumentException)
        {
            MessageBox.Show(
                this,
                exception.Message,
                "Could not create project",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
    }

    private void CreateProject_OnClick(object sender, RoutedEventArgs e) => CreateProject();

    private void Minimize_OnClick(object sender, RoutedEventArgs e) =>
        WindowState = WindowState.Minimized;

    private void Maximize_OnClick(object sender, RoutedEventArgs e) =>
        WindowState = WindowState == WindowState.Maximized
            ? WindowState.Normal
            : WindowState.Maximized;

    private void Close_OnClick(object sender, RoutedEventArgs e) => Close();
}
