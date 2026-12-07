using System.Collections.ObjectModel;
using System.ComponentModel;
using System.IO;
using System.Runtime.CompilerServices;
using System.Windows.Input;
using RePhoGE.Editor.Models;
using RePhoGE.Editor.Services;

namespace RePhoGE.Editor.ViewModels;

public sealed class MainWindowViewModel : INotifyPropertyChanged
{
    private static readonly HashSet<string> EditableTextExtensions = new(StringComparer.OrdinalIgnoreCase)
    {
        ".txt", ".md", ".cs", ".glsl", ".vert", ".frag", ".comp", ".json", ".mat", ".anim", ".world"
    };

    private readonly WorldFileService _worldFileService = new();
    private readonly ProjectFileService _projectFileService = new();
    private readonly MaterialFileService _materialFileService = new();
    private SceneNode? _selectedObject;
    private WorldDocument? _worldDocument;
    private string? _contentRoot;
    private string? _currentContentPath;
    private string? _projectPath;
    private string? _projectManifestPath;
    private string _projectName = "No project open";
    private string _status = "Choose a .proj.rephoge project file or open the DREAMCORE sample";
    private bool _isDirty;
    private bool _isLoadingScene;
    private bool _worldIsReadOnly;
    private AssetDocument? _selectedDocument;

    public MainWindowViewModel()
    {
        OpenDemoCommand = new RelayCommand(_ => OpenDemoProject());
        SaveCommand = new RelayCommand(
            _ => SaveCurrentDocument(),
            _ => (_selectedDocument?.IsDirty == true && !_selectedDocument.IsReadOnly) ||
                 (_worldDocument is not null && IsDirty && !_worldIsReadOnly));
        CloseProjectCommand = new RelayCommand(_ => CloseProject(), _ => HasProject);
        NavigateToParentCommand = new RelayCommand(_ => NavigateToParent(), _ => CanNavigateUp);
        OpenProjectTreeItemCommand = new RelayCommand(OpenProjectTreeItem);
        CloseDocumentCommand = new RelayCommand(CloseDocument);
        SaveAssetDocumentCommand = new RelayCommand(
            parameter =>
            {
                if (parameter is AssetDocument document)
                {
                    SaveAssetDocument(document);
                }
            },
            parameter => parameter is AssetDocument document && document.IsDirty && !document.IsReadOnly);
    }

    public ObservableCollection<SceneNode> RootNodes { get; } = [];
    public ObservableCollection<AssetEntry> Assets { get; } = [];
    public ObservableCollection<ProjectTreeEntry> ProjectTreeRoots { get; } = [];
    public ObservableCollection<AssetDocument> OpenDocuments { get; } = [];
    public ObservableCollection<LogEntry> Logs { get; } = [];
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

    public AssetDocument? SelectedDocument
    {
        get => _selectedDocument;
        set
        {
            if (SetField(ref _selectedDocument, value))
            {
                OnPropertyChanged(nameof(SaveStatus));
                (SaveCommand as RelayCommand)?.Refresh();
                (SaveAssetDocumentCommand as RelayCommand)?.Refresh();
            }
        }
    }

    public bool HasProject => _projectPath is not null;
    public bool HasPendingEdits => IsDirty || OpenDocuments.Any(document => document.IsDirty);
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
    public string ContentLocation => _projectPath is null || _currentContentPath is null
        ? "No project content loaded"
        : Path.GetRelativePath(_projectPath, _currentContentPath);
    public string CurrentContentPath => _currentContentPath ?? string.Empty;
    public string ProjectManifestName => _projectManifestPath is null
        ? "No project manifest"
        : Path.GetFileName(_projectManifestPath);
    public string ProjectManifestPath => _projectManifestPath ?? string.Empty;
    public bool CanNavigateUp =>
        _currentContentPath is not null &&
        _projectPath is not null &&
        !string.Equals(_currentContentPath, _projectPath, StringComparison.OrdinalIgnoreCase);
    public string SceneFileName => _worldDocument is null ? "No scene open" : Path.GetFileName(_worldDocument.Path);
    public string SceneName => RootNodes.FirstOrDefault()?.Name ?? "No scene open";
    public string ScenePath => _worldDocument?.Path ?? string.Empty;
    public int SceneObjectCount => RootNodes.FirstOrDefault()?.Children.Count ?? 0;
    public int CurrentFolderFileCount =>
        ProjectTreeRoots.Count(entry => !entry.IsDirectory && entry.Kind != "PROJECT FILE");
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

    public string SaveStatus =>
        SelectedDocument?.IsDirty == true || IsDirty ? "UNSAVED CHANGES" : "SAVED";
    public ICommand OpenDemoCommand { get; }
    public ICommand SaveCommand { get; }
    public ICommand CloseProjectCommand { get; }
    public ICommand NavigateToParentCommand { get; }
    public ICommand OpenProjectTreeItemCommand { get; }
    public ICommand CloseDocumentCommand { get; }
    public ICommand SaveAssetDocumentCommand { get; }

    public event PropertyChangedEventHandler? PropertyChanged;
    public event Action<AssetEntry>? AssetOpenRequested;

    public bool OpenProject(string manifestPath)
    {
        if (HasUnsavedChanges())
        {
            Status = "Save or close unsaved documents before opening another project.";
            AddLog("WARNING", Status, "#F1B95D");
            return false;
        }

        try
        {
            var project = _projectFileService.Load(manifestPath);
            var contentEntries = BuildContentEntries(
                project.ContentPath,
                project.ContentPath,
                project.RootPath,
                project.ManifestPath);
            var files = contentEntries
                .Where(entry => !entry.IsDirectory)
                .Select(entry => CreateAssetEntry(project.ContentPath, entry.FullPath))
                .ToList();

            _projectPath = project.RootPath;
            _contentRoot = project.ContentPath;
            _currentContentPath = project.ContentPath;
            _projectManifestPath = project.ManifestPath;
            ProjectName = project.Name;
            ClearOpenWorlds();
            LoadCurrentContent();

            ProjectTreeRoots.Clear();
            foreach (var entry in contentEntries)
            {
                ProjectTreeRoots.Add(entry);
            }

            OnPropertyChanged(nameof(HasProject));
            OnPropertyChanged(nameof(ProjectPath));
            OnPropertyChanged(nameof(ContentLocation));
            OnPropertyChanged(nameof(CurrentContentPath));
            OnPropertyChanged(nameof(ProjectManifestName));
            OnPropertyChanged(nameof(ProjectManifestPath));
            OnPropertyChanged(nameof(CanNavigateUp));
            OnPropertyChanged(nameof(CurrentFolderFileCount));
            (CloseProjectCommand as RelayCommand)?.Refresh();
            (NavigateToParentCommand as RelayCommand)?.Refresh();
            RootNodes.Clear();
            CloseAllDocuments();
            SelectedObject = null;
            _worldDocument = null;
            _worldIsReadOnly = false;
            IsDirty = false;
            OnPropertyChanged(nameof(IsSceneOpen));
            OnPropertyChanged(nameof(SceneFileName));
            OnPropertyChanged(nameof(ScenePath));
            OnPropertyChanged(nameof(SceneName));
            OnPropertyChanged(nameof(SceneObjectCount));

            var firstWorld = files.FirstOrDefault(path =>
                Path.GetExtension(path).Equals(".world", StringComparison.OrdinalIgnoreCase));
            if (firstWorld is not null)
            {
                OpenWorld(firstWorld);
            }
            else
            {
                Status = "Project opened. No .world scene exists directly in its Content folder.";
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

        if (Path.GetExtension(asset.FullPath).Equals(".world", StringComparison.OrdinalIgnoreCase))
        {
            if (asset.IsReadOnly)
            {
                OpenAssetDocument(asset);
            }
            else
            {
                OpenWorld(asset.FullPath);
            }

            return;
        }

        OpenAssetDocument(asset);
    }

    private void OpenProjectTreeItem(object? parameter)
    {
        if (parameter is not ProjectTreeEntry entry ||
            _projectPath is null ||
            _contentRoot is null ||
            _currentContentPath is null ||
            !IsWithinPath(entry.FullPath, _projectPath) ||
            !string.Equals(
                Path.GetDirectoryName(Path.GetFullPath(entry.FullPath)),
                _currentContentPath,
                StringComparison.OrdinalIgnoreCase))
        {
            return;
        }

        if (entry.IsDirectory)
        {
            NavigateToDirectory(entry.FullPath);
            return;
        }

        OpenContentItem(CreateAssetEntry(_projectPath, entry.FullPath, entry.IsReadOnly));
    }

    private void NavigateToParent()
    {
        if (!CanNavigateUp || _currentContentPath is null)
        {
            return;
        }

        var parentPath = Path.GetDirectoryName(_currentContentPath);
        if (parentPath is not null)
        {
            NavigateToDirectory(parentPath);
        }
    }

    private void NavigateToDirectory(string path)
    {
        if (_projectPath is null || _contentRoot is null || _projectManifestPath is null)
        {
            return;
        }

        try
        {
            var fullPath = Path.GetFullPath(path);
            if (!IsWithinPath(fullPath, _projectPath) ||
                !Directory.Exists(fullPath) ||
                IsReparsePoint(fullPath))
            {
                Status = "That folder is unavailable or outside the project directory.";
                AddLog("WARNING", Status, "#F1B95D");
                return;
            }

            var entries = BuildContentEntries(
                fullPath,
                _contentRoot,
                _projectPath,
                _projectManifestPath);
            _currentContentPath = fullPath;
            ProjectTreeRoots.Clear();
            foreach (var entry in entries)
            {
                ProjectTreeRoots.Add(entry);
            }

            OnPropertyChanged(nameof(ContentLocation));
            OnPropertyChanged(nameof(CurrentContentPath));
            OnPropertyChanged(nameof(CanNavigateUp));
            OnPropertyChanged(nameof(CurrentFolderFileCount));
            (NavigateToParentCommand as RelayCommand)?.Refresh();
            Status = $"Browsing {Path.GetRelativePath(_projectPath!, fullPath)}";
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or ArgumentException)
        {
            Status = $"Could not read folder: {exception.Message}";
            AddLog("ERROR", Status, "#F07878");
        }
    }

    private void OpenAssetDocument(AssetEntry asset)
    {
        var isProjectManifest = asset.FullPath.EndsWith(
            ProjectFileService.ManifestSuffix,
            StringComparison.OrdinalIgnoreCase);
        if (!isProjectManifest && !EditableTextExtensions.Contains(Path.GetExtension(asset.FullPath)))
        {
            Status = $"No text editor is available for {asset.Kind} files.";
            AddLog("INFO", Status, "#59D7E8");
            return;
        }

        try
        {
            var existing = OpenDocuments.FirstOrDefault(document =>
                string.Equals(document.Path, asset.FullPath, StringComparison.OrdinalIgnoreCase));
            if (existing is not null)
            {
                SelectedDocument = existing;
                return;
            }

            AssetDocument document;
            if (Path.GetExtension(asset.FullPath).Equals(".mat", StringComparison.OrdinalIgnoreCase))
            {
                var material = _materialFileService.Load(asset.FullPath, asset.IsReadOnly);
                document = new AssetDocument(asset.FullPath, string.Empty, material);
            }
            else
            {
                document = new AssetDocument(
                    asset.FullPath,
                    File.ReadAllText(asset.FullPath),
                    asset.IsReadOnly);
            }

            document.PropertyChanged += OnAssetDocumentChanged;
            OpenDocuments.Add(document);
            SelectedDocument = document;
            Status = $"Opened {document.Title}";
            AddLog("OPEN", $"Opened {asset.Detail}", "#5ED6A1");
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or InvalidDataException)
        {
            Status = $"Could not open asset: {exception.Message}";
            AddLog("ERROR", Status, "#F07878");
        }
    }

    private void SaveCurrentDocument()
    {
        if (SelectedDocument?.IsDirty == true)
        {
            SaveAssetDocument(SelectedDocument);
            return;
        }

        if (IsDirty)
        {
            SaveScene();
        }
    }

    private void SaveAssetDocument(AssetDocument document)
    {
        if (document.IsReadOnly)
        {
            Status = $"{document.Title} is in a protected project folder and cannot be changed.";
            AddLog("WARNING", Status, "#F1B95D");
            return;
        }

        try
        {
            if (document.Material is not null)
            {
                _materialFileService.Save(document.Path, document.Material);
            }
            else
            {
                File.WriteAllText(document.Path, document.Text);
            }

            document.MarkSaved();
            Status = $"Saved {document.Title}";
            AddLog("SAVE", $"Saved {document.Path}", "#5ED6A1");
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or InvalidDataException)
        {
            Status = $"Could not save asset: {exception.Message}";
            AddLog("ERROR", Status, "#F07878");
        }

        (SaveCommand as RelayCommand)?.Refresh();
        (SaveAssetDocumentCommand as RelayCommand)?.Refresh();
        OnPropertyChanged(nameof(SaveStatus));
    }

    private void CloseDocument(object? parameter)
    {
        if (parameter is not AssetDocument document)
        {
            return;
        }

        document.PropertyChanged -= OnAssetDocumentChanged;
        OpenDocuments.Remove(document);
        if (SelectedDocument == document)
        {
            SelectedDocument = OpenDocuments.LastOrDefault();
        }

        Status = $"Closed {document.Title}";
        OnPropertyChanged(nameof(SaveStatus));
        (SaveCommand as RelayCommand)?.Refresh();
    }

    private void CloseAllDocuments()
    {
        foreach (var document in OpenDocuments)
        {
            document.PropertyChanged -= OnAssetDocumentChanged;
        }

        OpenDocuments.Clear();
        SelectedDocument = null;
    }

    private bool HasUnsavedChanges() => HasPendingEdits;

    private void OnAssetDocumentChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName is nameof(AssetDocument.IsDirty) or nameof(AssetDocument.Text))
        {
            OnPropertyChanged(nameof(SaveStatus));
            (SaveCommand as RelayCommand)?.Refresh();
        }
    }

    private void OpenWorld(string path)
    {
        if (_contentRoot is null || !IsWithinPath(path, _contentRoot))
        {
            Status = "Scenes outside the editable Content folder are read-only and cannot be opened for editing.";
            AddLog("WARNING", Status, "#F1B95D");
            return;
        }

        try
        {
            var document = _worldFileService.Load(path);
            var root = WorldFileService.CreateSceneTree(document);

            SelectedDocument = null;
            _isLoadingScene = true;
            _worldDocument = document;
            _worldIsReadOnly = false;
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
        if (HasUnsavedChanges())
        {
            Status = "Save or close unsaved documents before closing the project.";
            AddLog("WARNING", Status, "#F1B95D");
            return;
        }

        _projectPath = null;
        _contentRoot = null;
        _currentContentPath = null;
        _projectManifestPath = null;
        _worldDocument = null;
        _worldIsReadOnly = false;
        ProjectName = "No project open";
        Assets.Clear();
        ProjectTreeRoots.Clear();
        RootNodes.Clear();
        CloseAllDocuments();
        SelectedObject = null;
        IsDirty = false;
        Status = "Project closed";
        OnPropertyChanged(nameof(HasProject));
        OnPropertyChanged(nameof(IsSceneOpen));
        OnPropertyChanged(nameof(ProjectPath));
        OnPropertyChanged(nameof(ContentLocation));
        OnPropertyChanged(nameof(CurrentContentPath));
        OnPropertyChanged(nameof(ProjectManifestName));
        OnPropertyChanged(nameof(ProjectManifestPath));
        OnPropertyChanged(nameof(CanNavigateUp));
        OnPropertyChanged(nameof(CurrentFolderFileCount));
        OnPropertyChanged(nameof(SceneFileName));
        OnPropertyChanged(nameof(ScenePath));
        OnPropertyChanged(nameof(SceneName));
        OnPropertyChanged(nameof(SceneObjectCount));
        (CloseProjectCommand as RelayCommand)?.Refresh();
        (NavigateToParentCommand as RelayCommand)?.Refresh();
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

    private static AssetEntry CreateAssetEntry(string contentRoot, string path)
        => CreateAssetEntry(contentRoot, path, isReadOnly: false);

    private static AssetEntry CreateAssetEntry(string contentRoot, string path, bool isReadOnly)
    {
        var extension = Path.GetExtension(path);
        var isProjectManifest = path.EndsWith(
            ProjectFileService.ManifestSuffix,
            StringComparison.OrdinalIgnoreCase);
        var (kind, glyph, color) = isProjectManifest
            ? ("PROJECT", "▣", "#9B7BFF")
            : extension.ToLowerInvariant() switch
        {
            ".world" => ("SCENE", "◈", "#9B7BFF"),
            ".mat" => ("MATERIAL", "◉", "#59D7E8"),
            ".md" => ("DOCUMENT", "≡", "#A5A8B5"),
            ".cs" => ("SCRIPT", "⌘", "#65B7D8"),
            _ => (string.IsNullOrEmpty(extension) ? "FILE" : extension.TrimStart('.').ToUpperInvariant(),
                "◇", "#59D7E8")
        };
        var relativePath = Path.GetRelativePath(contentRoot, path);
        return new AssetEntry(Path.GetFileName(path), kind, glyph, color, relativePath, path, isReadOnly);
    }

    private static List<ProjectTreeEntry> BuildContentEntries(
        string directoryPath,
        string contentRoot,
        string projectRoot,
        string manifestPath)
    {
        var entries = new List<ProjectTreeEntry>();
        var isProjectRoot = string.Equals(
            directoryPath,
            projectRoot,
            StringComparison.OrdinalIgnoreCase);
        if (isProjectRoot)
        {
            entries.Add(new ProjectTreeEntry(
                Path.GetFileName(manifestPath),
                "PROJECT FILE",
                "▣",
                "#9B7BFF",
                manifestPath,
                isDirectory: false,
                isReadOnly: true));
        }

        foreach (var path in Directory.EnumerateDirectories(directoryPath)
                     .Where(path => !IsReparsePoint(path))
                     .OrderBy(Path.GetFileName, StringComparer.OrdinalIgnoreCase))
        {
            var editable = IsWithinPath(path, contentRoot);
            entries.Add(new ProjectTreeEntry(
                Path.GetFileName(path),
                isProjectRoot ? Path.GetFileName(path).ToUpperInvariant() : "FOLDER",
                "▸",
                editable ? "#5ED6A1" : "#6F7483",
                path,
                isDirectory: true,
                isReadOnly: !editable));
        }

        foreach (var path in Directory.EnumerateFiles(directoryPath)
                     .Where(path => !IsReparsePoint(path))
                     .Where(path => !path.Equals(manifestPath, StringComparison.OrdinalIgnoreCase))
                     .OrderBy(Path.GetFileName, StringComparer.OrdinalIgnoreCase))
        {
            var isReadOnly = !IsWithinPath(path, contentRoot);
            var asset = CreateAssetEntry(isReadOnly ? projectRoot : contentRoot, path, isReadOnly);
            entries.Add(new ProjectTreeEntry(
                asset.Name,
                asset.Kind,
                asset.Glyph,
                asset.Color,
                asset.FullPath,
                isDirectory: false,
                asset.IsReadOnly));
        }

        return entries;
    }

    private static bool IsWithinPath(string path, string directory)
    {
        var relative = Path.GetRelativePath(Path.GetFullPath(directory), Path.GetFullPath(path));
        return relative == "." ||
            (!Path.IsPathRooted(relative) &&
             relative != ".." &&
             !relative.StartsWith(".." + Path.DirectorySeparatorChar, StringComparison.Ordinal));
    }

    private static bool IsReparsePoint(string path) =>
        (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0;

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
