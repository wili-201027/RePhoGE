using System.Collections.ObjectModel;
using System.ComponentModel;
using System.IO;
using System.Runtime.CompilerServices;
using System.Windows.Data;
using System.Windows.Input;
using RePhoGE.Editor.Models;
using RePhoGE.Editor.Services;

namespace RePhoGE.Editor.ViewModels;

public sealed class MainWindowViewModel : INotifyPropertyChanged
{
    private readonly WorldFileService _worldFileService = new();
    private readonly ProjectFileService _projectFileService = new();
    private SceneNode? _selectedObject;
    private WorldDocument? _worldDocument;
    private string? _contentRoot;
    private string? _projectPath;
    private string _projectName = "No project open";
    private string _status = "Choose a .proj.rephoge project file or open the DREAMCORE sample";
    private string _assetFilter = string.Empty;
    private bool _isDirty;
    private bool _isLoadingScene;

    public MainWindowViewModel()
    {
        AssetsView = CollectionViewSource.GetDefaultView(Assets);
        AssetsView.Filter = FilterAsset;
        OpenDemoCommand = new RelayCommand(_ => OpenDemoProject());
        SaveCommand = new RelayCommand(_ => SaveScene(), _ => _worldDocument is not null && IsDirty);
        CloseProjectCommand = new RelayCommand(_ => CloseProject(), _ => HasProject);
        OpenContentItemCommand = new RelayCommand(OpenContentItem);
    }

    public ObservableCollection<SceneNode> RootNodes { get; } = [];
    public ObservableCollection<AssetEntry> Assets { get; } = [];
    public ObservableCollection<LogEntry> Logs { get; } = [];
    public ICollectionView AssetsView { get; }

    public SceneNode? SelectedObject
    {
        get => _selectedObject;
        set
        {
            if (SetField(ref _selectedObject, value))
            {
                OnPropertyChanged(nameof(SelectionLabel));
                OnPropertyChanged(nameof(SelectionKind));
            }
        }
    }

    public bool HasProject => _projectPath is not null;
    public bool IsSceneOpen => _worldDocument is not null;
    public string ProjectName
    {
        get => _projectName;
        private set => SetField(ref _projectName, value);
    }

    public string ProjectPath => _projectPath ?? string.Empty;
    public string ContentLocation => _contentRoot is null ? "No project content loaded" : Path.GetRelativePath(_projectPath!, _contentRoot);
    public string SceneFileName => _worldDocument is null ? "No scene open" : Path.GetFileName(_worldDocument.Path);
    public string SceneName => RootNodes.FirstOrDefault()?.Name ?? "No scene open";
    public string ScenePath => _worldDocument?.Path ?? string.Empty;
    public int SceneObjectCount => RootNodes.FirstOrDefault()?.Children.Count ?? 0;
    public int ContentFileCount => Assets.Count;
    public string SelectionLabel => SelectedObject?.Name ?? "Nothing selected";
    public string SelectionKind => SelectedObject?.Kind ?? "Select an object in the scene";
    public string Status
    {
        get => _status;
        private set => SetField(ref _status, value);
    }

    public bool IsDirty
    {
        get => _isDirty;
        private set
        {
            if (SetField(ref _isDirty, value))
            {
                OnPropertyChanged(nameof(SaveStatus));
                (SaveCommand as RelayCommand)?.Refresh();
            }
        }
    }

    public string SaveStatus => IsDirty ? "UNSAVED CHANGES" : "SAVED";
    public string AssetFilter
    {
        get => _assetFilter;
        set
        {
            if (SetField(ref _assetFilter, value))
            {
                AssetsView.Refresh();
            }
        }
    }

    public ICommand OpenDemoCommand { get; }
    public ICommand SaveCommand { get; }
    public ICommand CloseProjectCommand { get; }
    public ICommand OpenContentItemCommand { get; }

    public event PropertyChangedEventHandler? PropertyChanged;

    public bool OpenProject(string manifestPath)
    {
        try
        {
            var project = _projectFileService.Load(manifestPath);
            var files = Directory.EnumerateFiles(project.ContentPath, "*", SearchOption.AllDirectories)
                .OrderBy(path => path, StringComparer.OrdinalIgnoreCase)
                .Select(path => CreateAssetEntry(project.ContentPath, path))
                .ToList();

            _projectPath = project.RootPath;
            _contentRoot = project.ContentPath;
            ProjectName = project.Name;
            Assets.Clear();
            foreach (var asset in files)
            {
                Assets.Add(asset);
            }

            OnPropertyChanged(nameof(HasProject));
            OnPropertyChanged(nameof(ProjectPath));
            OnPropertyChanged(nameof(ContentLocation));
            OnPropertyChanged(nameof(ContentFileCount));
            (CloseProjectCommand as RelayCommand)?.Refresh();
            RootNodes.Clear();
            SelectedObject = null;
            _worldDocument = null;
            IsDirty = false;
            OnPropertyChanged(nameof(IsSceneOpen));
            OnPropertyChanged(nameof(SceneFileName));
            OnPropertyChanged(nameof(ScenePath));
            OnPropertyChanged(nameof(SceneName));
            OnPropertyChanged(nameof(SceneObjectCount));

            var firstWorld = files.FirstOrDefault(asset =>
                Path.GetExtension(asset.FullPath).Equals(".world", StringComparison.OrdinalIgnoreCase));
            if (firstWorld is not null)
            {
                OpenWorld(firstWorld.FullPath);
            }
            else
            {
                Status = "Project opened. No .world scene exists in its Content folder.";
            }

            AddLog("PROJECT", $"Opened {project.ManifestPath}", "#5ED6A1");
            return true;
        }
        catch (InvalidDataException exception)
        {
            Status = exception.Message;
            AddLog("ERROR", Status, "#F07878");
            return false;
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or ArgumentException)
        {
            Status = $"Could not open project: {exception.Message}";
            AddLog("ERROR", Status, "#F07878");
            return false;
        }
    }

    public void AddLog(string level, string message, string color)
    {
        Logs.Insert(0, new LogEntry(DateTime.Now.ToString("HH:mm:ss"), level, message, color));
        while (Logs.Count > 80)
        {
            Logs.RemoveAt(Logs.Count - 1);
        }
    }

    private void OpenDemoProject()
    {
        var demoProject = ProjectFileService.FindDefaultDemoProject();
        if (demoProject is null)
        {
            Status = "RePhoGE.proj.rephoge was not found. Open a valid project file.";
            AddLog("ERROR", Status, "#F07878");
            return;
        }

        OpenProject(demoProject);
    }

    private void OpenContentItem(object? parameter)
    {
        if (parameter is not AssetEntry asset)
        {
            return;
        }

        if (!Path.GetExtension(asset.FullPath).Equals(".world", StringComparison.OrdinalIgnoreCase))
        {
            Status = $"No viewer is available for {asset.Kind} files yet.";
            AddLog("INFO", Status, "#59D7E8");
            return;
        }

        OpenWorld(asset.FullPath);
    }

    private void OpenWorld(string path)
    {
        try
        {
            var document = _worldFileService.Load(path);
            var root = WorldFileService.CreateSceneTree(document);

            _isLoadingScene = true;
            _worldDocument = document;
            RootNodes.Clear();
            RootNodes.Add(root);
            SelectedObject = root.Children.FirstOrDefault() ?? root;
            foreach (var section in document.Sections)
            {
                foreach (var property in section.Properties)
                {
                    property.PropertyChanged += OnScenePropertyChanged;
                }
            }

            IsDirty = false;
            _isLoadingScene = false;
            Status = $"Loaded {Path.GetFileName(path)}";
            OnPropertyChanged(nameof(IsSceneOpen));
            OnPropertyChanged(nameof(SceneFileName));
            OnPropertyChanged(nameof(ScenePath));
            OnPropertyChanged(nameof(SceneName));
            OnPropertyChanged(nameof(SceneObjectCount));
            AddLog("SCENE", $"Loaded {Path.GetFileName(path)} ({root.Children.Count} objects)", "#5ED6A1");
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException)
        {
            _isLoadingScene = false;
            Status = $"Could not load scene: {exception.Message}";
            AddLog("ERROR", Status, "#F07878");
        }
    }

    private void SaveScene()
    {
        if (_worldDocument is null)
        {
            return;
        }

        try
        {
            File.WriteAllText(_worldDocument.Path, _worldFileService.Serialize(_worldDocument));
            IsDirty = false;
            Status = $"Saved {Path.GetFileName(_worldDocument.Path)}";
            AddLog("SAVE", $"Saved scene to {_worldDocument.Path}", "#5ED6A1");
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException)
        {
            Status = $"Could not save scene: {exception.Message}";
            AddLog("ERROR", Status, "#F07878");
        }
    }

    private void CloseProject()
    {
        _projectPath = null;
        _contentRoot = null;
        _worldDocument = null;
        ProjectName = "No project open";
        Assets.Clear();
        RootNodes.Clear();
        SelectedObject = null;
        IsDirty = false;
        Status = "Project closed";
        OnPropertyChanged(nameof(HasProject));
        OnPropertyChanged(nameof(IsSceneOpen));
        OnPropertyChanged(nameof(ProjectPath));
        OnPropertyChanged(nameof(ContentLocation));
        OnPropertyChanged(nameof(ContentFileCount));
        OnPropertyChanged(nameof(SceneFileName));
        OnPropertyChanged(nameof(ScenePath));
        OnPropertyChanged(nameof(SceneName));
        OnPropertyChanged(nameof(SceneObjectCount));
        (CloseProjectCommand as RelayCommand)?.Refresh();
        AddLog("PROJECT", "Project closed", "#F1B95D");
    }

    private void OnScenePropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (!_isLoadingScene && e.PropertyName == nameof(WorldProperty.Value))
        {
            IsDirty = true;
            Status = "Scene has unsaved changes";
            OnPropertyChanged(nameof(SceneObjectCount));
        }
    }

    private bool FilterAsset(object item)
    {
        return item is AssetEntry asset &&
            (string.IsNullOrWhiteSpace(AssetFilter) ||
             asset.Name.Contains(AssetFilter, StringComparison.OrdinalIgnoreCase) ||
             asset.Kind.Contains(AssetFilter, StringComparison.OrdinalIgnoreCase) ||
             asset.Detail.Contains(AssetFilter, StringComparison.OrdinalIgnoreCase));
    }

    private static AssetEntry CreateAssetEntry(string contentRoot, string path)
    {
        var extension = Path.GetExtension(path);
        var (kind, glyph, color) = extension.ToLowerInvariant() switch
        {
            ".world" => ("WORLD", "◈", "#9B7BFF"),
            ".md" => ("DOCUMENT", "≡", "#A5A8B5"),
            _ => (string.IsNullOrEmpty(extension) ? "FILE" : extension.TrimStart('.').ToUpperInvariant(),
                "◇", "#59D7E8")
        };
        var relativePath = Path.GetRelativePath(contentRoot, path);
        return new AssetEntry(Path.GetFileName(path), kind, glyph, color, relativePath, path);
    }

    private bool SetField<T>(ref T field, T value, [CallerMemberName] string? propertyName = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value))
        {
            return false;
        }

        field = value;
        OnPropertyChanged(propertyName);
        return true;
    }

    private void OnPropertyChanged([CallerMemberName] string? propertyName = null)
    {
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
    }
}
