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
    private string? _currentContentPath;
    private string? _projectPath;
    private string _projectName = "No project open";
    private string _status = "Choose a .proj.rephoge project file or open the DREAMCORE sample";
    private string _assetFilter = string.Empty;
    private bool _isDirty;
    private bool _isLoadingScene;
    private WorldTab? _activeWorld;
    private int _contentFileCount;

    public MainWindowViewModel()
    {
        AssetsView = CollectionViewSource.GetDefaultView(Assets);
        AssetsView.Filter = FilterAsset;
        OpenDemoCommand = new RelayCommand(_ => OpenDemoProject());
        SaveCommand = new RelayCommand(_ => SaveScene(), _ => _worldDocument is not null && IsDirty);
        CloseProjectCommand = new RelayCommand(_ => CloseProject(), _ => HasProject);
        OpenContentItemCommand = new RelayCommand(OpenContentItem);
        NavigateToParentCommand = new RelayCommand(_ => NavigateToParent(), _ => CanNavigateUp);
    }

    public ObservableCollection<SceneNode> RootNodes { get; } = [];
    public ObservableCollection<AssetEntry> Assets { get; } = [];
    public ObservableCollection<WorldTab> OpenWorlds { get; } = [];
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
    public bool CanNavigateUp =>
        _currentContentPath is not null &&
        _contentRoot is not null &&
        !Path.GetFullPath(_currentContentPath).Equals(
            Path.GetFullPath(_contentRoot),
            StringComparison.OrdinalIgnoreCase);
    public WorldTab? ActiveWorld
    {
        get => _activeWorld;
        set => ActivateWorld(value);
    }
    public string ProjectName
    {
        get => _projectName;
        private set => SetField(ref _projectName, value);
    }

    public string ProjectPath => _projectPath ?? string.Empty;
    public string ContentLocation => _currentContentPath is null || _projectPath is null
        ? "No project content loaded"
        : Path.GetRelativePath(_projectPath, _currentContentPath);
    public string SceneFileName => _activeWorld?.FileName ?? "No scene open";
    public string SceneName => _activeWorld?.SceneName ?? "No scene open";
    public string ScenePath => _activeWorld?.Path ?? string.Empty;
    public int SceneObjectCount => _activeWorld?.SceneObjectCount ?? 0;
    public int ContentFileCount => _contentFileCount;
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
    public ICommand NavigateToParentCommand { get; }

    public event PropertyChangedEventHandler? PropertyChanged;
    public event Action<AssetEntry>? AssetOpenRequested;

    public bool OpenProject(string manifestPath)
    {
        try
        {
            var project = _projectFileService.Load(manifestPath);
            var files = EnumerateContentFiles(project.ContentPath)
                .OrderBy(path => path, StringComparer.OrdinalIgnoreCase)
                .ToList();

            _projectPath = project.RootPath;
            _contentRoot = project.ContentPath;
            _currentContentPath = project.ContentPath;
            _contentFileCount = files.Count;
            ProjectName = project.Name;
            ClearOpenWorlds();
            LoadCurrentContent();

            OnPropertyChanged(nameof(HasProject));
            OnPropertyChanged(nameof(ProjectPath));
            OnPropertyChanged(nameof(ContentLocation));
            OnPropertyChanged(nameof(ContentFileCount));
            OnPropertyChanged(nameof(CanNavigateUp));
            (CloseProjectCommand as RelayCommand)?.Refresh();
            ClearActiveWorld();

            var firstWorld = files.FirstOrDefault(path =>
                Path.GetExtension(path).Equals(".world", StringComparison.OrdinalIgnoreCase));
            if (firstWorld is not null)
            {
                OpenWorld(firstWorld);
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

        if (asset.IsDirectory)
        {
            _currentContentPath = asset.FullPath;
            LoadCurrentContent();
            return;
        }

        if (Path.GetExtension(asset.FullPath).Equals(".world", StringComparison.OrdinalIgnoreCase))
        {
            OpenWorld(asset.FullPath);
            return;
        }

        AssetOpenRequested?.Invoke(asset);
    }

    private void OpenWorld(string path)
    {
        var existing = OpenWorlds.FirstOrDefault(world =>
            world.Path.Equals(path, StringComparison.OrdinalIgnoreCase));
        if (existing is not null)
        {
            ActiveWorld = existing;
            return;
        }

        try
        {
            var document = _worldFileService.Load(path);
            var root = WorldFileService.CreateSceneTree(document);
            var tab = new WorldTab(document, root);
            OpenWorlds.Add(tab);
            ActiveWorld = tab;
            Status = $"Loaded {Path.GetFileName(path)}";
            AddLog("SCENE", $"Loaded {Path.GetFileName(path)} ({root.Children.Count} objects)", "#5ED6A1");
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or InvalidDataException)
        {
            _isLoadingScene = false;
            Status = $"Could not load scene: {exception.Message}";
            AddLog("ERROR", Status, "#F07878");
        }
    }

    private void NavigateToParent()
    {
        if (!CanNavigateUp || _currentContentPath is null)
        {
            return;
        }

        _currentContentPath = Directory.GetParent(_currentContentPath)?.FullName ?? _contentRoot;
        LoadCurrentContent();
    }

    private void LoadCurrentContent()
    {
        if (_contentRoot is null || _currentContentPath is null)
        {
            return;
        }

        var entries = new List<AssetEntry>();
        entries.AddRange(Directory.EnumerateDirectories(_currentContentPath)
            .Where(IsNotReparsePoint)
            .Select(path => CreateAssetEntry(_contentRoot, path, isDirectory: true)));
        entries.AddRange(Directory.EnumerateFiles(_currentContentPath)
            .Where(IsNotReparsePoint)
            .Select(path => CreateAssetEntry(_contentRoot, path, isDirectory: false)));

        Assets.Clear();
        foreach (var entry in entries
                     .OrderByDescending(entry => entry.IsDirectory)
                     .ThenBy(entry => entry.Name, StringComparer.OrdinalIgnoreCase))
        {
            Assets.Add(entry);
        }

        AssetsView.Refresh();
        OnPropertyChanged(nameof(ContentLocation));
        OnPropertyChanged(nameof(CanNavigateUp));
        (NavigateToParentCommand as RelayCommand)?.Refresh();
    }

    private void ActivateWorld(WorldTab? world)
    {
        if (ReferenceEquals(_activeWorld, world))
        {
            return;
        }

        if (_activeWorld is not null)
        {
            _activeWorld.IsDirty = IsDirty;
            SubscribeToWorld(_activeWorld.Document, subscribe: false);
        }

        _activeWorld = world;
        _worldDocument = world?.Document;
        _isLoadingScene = true;
        RootNodes.Clear();
        if (world is not null)
        {
            RootNodes.Add(world.Root);
            SelectedObject = world.Root.Children.FirstOrDefault() ?? world.Root;
            SubscribeToWorld(world.Document, subscribe: true);
        }
        else
        {
            SelectedObject = null;
        }

        IsDirty = world?.IsDirty ?? false;
        _isLoadingScene = false;
        OnPropertyChanged(nameof(ActiveWorld));
        OnPropertyChanged(nameof(IsSceneOpen));
        OnPropertyChanged(nameof(SceneFileName));
        OnPropertyChanged(nameof(ScenePath));
        OnPropertyChanged(nameof(SceneName));
        OnPropertyChanged(nameof(SceneObjectCount));
    }

    private void SubscribeToWorld(WorldDocument document, bool subscribe)
    {
        foreach (var property in document.Sections.SelectMany(section => section.Properties))
        {
            if (subscribe)
            {
                property.PropertyChanged += OnScenePropertyChanged;
            }
            else
            {
                property.PropertyChanged -= OnScenePropertyChanged;
            }
        }
    }

    private void ClearActiveWorld() => ActivateWorld(null);

    private void ClearOpenWorlds()
    {
        ClearActiveWorld();
        OpenWorlds.Clear();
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
            if (_activeWorld is not null)
            {
                _activeWorld.IsDirty = false;
            }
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
        _currentContentPath = null;
        _contentFileCount = 0;
        ClearOpenWorlds();
        ClearActiveWorld();
        ProjectName = "No project open";
        Assets.Clear();
        AssetsView.Refresh();
        Status = "Project closed";
        OnPropertyChanged(nameof(HasProject));
        OnPropertyChanged(nameof(IsSceneOpen));
        OnPropertyChanged(nameof(ProjectPath));
        OnPropertyChanged(nameof(ContentLocation));
        OnPropertyChanged(nameof(ContentFileCount));
        OnPropertyChanged(nameof(CanNavigateUp));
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
            if (_activeWorld is not null)
            {
                _activeWorld.IsDirty = true;
            }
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

    private static IReadOnlyList<string> EnumerateContentFiles(string contentRoot)
    {
        var files = new List<string>();
        var directories = new Stack<string>();
        directories.Push(contentRoot);
        while (directories.Count > 0)
        {
            var directory = directories.Pop();
            foreach (var file in Directory.EnumerateFiles(directory))
            {
                if (IsNotReparsePoint(file))
                {
                    files.Add(file);
                }
            }

            foreach (var childDirectory in Directory.EnumerateDirectories(directory))
            {
                if (IsNotReparsePoint(childDirectory))
                {
                    directories.Push(childDirectory);
                }
            }
        }

        return files;
    }

    private static bool IsNotReparsePoint(string path) =>
        (File.GetAttributes(path) & FileAttributes.ReparsePoint) == 0;

    private static AssetEntry CreateAssetEntry(string contentRoot, string path, bool isDirectory)
    {
        var extension = Path.GetExtension(path).ToLowerInvariant();
        var (kind, glyph, color) = isDirectory
            ? ("FOLDER", "▰", "#E6B75B")
            : extension switch
        {
            ".world" => ("WORLD", "◈", "#9B7BFF"),
            ".mp3" => ("AUDIO", "♫", "#55C98B"),
            ".enum" => ("ENUM", "≡", "#E6A94A"),
            ".struct" => ("STRUCT", "▦", "#65B7D8"),
            ".vfx" => ("VFX", "✦", "#9B7BFF"),
            ".widget" => ("WIDGET", "▣", "#45C6C8"),
            ".character" => ("CHARACTER BLUEPRINT", "♟", "#55C98B"),
            ".mat" => ("MATERIAL", "◉", "#D57BFF"),
            ".stl" => ("MESH", "◇", "#A5A8B5"),
            ".md" => ("DOCUMENT", "≡", "#A5A8B5"),
            ".cs" => ("SCRIPT", "⌘", "#65B7D8"),
            _ => (string.IsNullOrEmpty(extension) ? "FILE" : extension.TrimStart('.').ToUpperInvariant(),
                "◇", "#59D7E8")
        };
        var relativePath = Path.GetRelativePath(contentRoot, path);
        return new AssetEntry(Path.GetFileName(path), kind, glyph, color, relativePath, path, isDirectory);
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
