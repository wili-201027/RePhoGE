using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Globalization;
using System.Runtime.CompilerServices;
using System.Windows.Input;

namespace RePhoGE.Editor.Models;

public sealed class SceneNode : INotifyPropertyChanged
{
    private readonly string _name;
    private readonly WorldProperty? _nameProperty;

    public SceneNode(
        string name,
        string kind,
        string glyph,
        string color,
        IEnumerable<WorldProperty>? properties = null)
    {
        _name = name;
        Kind = kind;
        Glyph = glyph;
        Color = color;

        if (properties is not null)
        {
            foreach (var property in properties)
            {
                Properties.Add(property);
                property.PropertyChanged += OnPropertyChanged;
                if (property.Name == "name")
                {
                    _nameProperty = property;
                }
            }
        }
    }

    public string Name => _nameProperty?.Value ?? _name;
    public string Kind { get; }
    public string Glyph { get; }
    public string Color { get; }
    public ObservableCollection<SceneNode> Children { get; } = [];
    public ObservableCollection<WorldProperty> Properties { get; } = [];

    public event PropertyChangedEventHandler? PropertyChanged;

    private void OnPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (sender == _nameProperty)
        {
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Name)));
        }
    }
}

public sealed class WorldProperty(string name, string value, int sourceLine) : INotifyPropertyChanged
{
    private string _value = value;

    public string Name { get; } = name;
    public int SourceLine { get; } = sourceLine;

    public string Value
    {
        get => _value;
        set
        {
            if (_value == value)
            {
                return;
            }

            _value = value;
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Value)));
        }
    }

    public event PropertyChangedEventHandler? PropertyChanged;
}

public sealed record AssetEntry(
    string Name,
    string Kind,
    string Glyph,
    string Color,
    string Detail,
    string FullPath,
    bool IsReadOnly = false);

public sealed class ProjectTreeEntry(
    string name,
    string kind,
    string glyph,
    string color,
    string fullPath,
    bool isDirectory,
    bool isReadOnly)
{
    public string Name { get; } = name;
    public string Kind { get; } = kind;
    public string Glyph { get; } = glyph;
    public string Color { get; } = color;
    public string FullPath { get; } = fullPath;
    public bool IsDirectory { get; } = isDirectory;
    public bool IsReadOnly { get; } = isReadOnly;
    public string AccessLabel => IsReadOnly ? "READ ONLY" : "EDITABLE";
    public bool IsExpanded { get; set; }
    public ObservableCollection<ProjectTreeEntry> Children { get; } = [];
}

public sealed class MaterialDefinition : INotifyPropertyChanged
{
    private string _name;
    private string _baseColor;
    private double _metallic;
    private double _roughness;
    private double _opacity;
    private double _transmission;
    private string _previewShape;
    private string _stlPath;

    public MaterialDefinition(
        string name,
        string baseColor,
        double metallic,
        double roughness,
        string previewShape,
        string stlPath,
        bool isReadOnly,
        MaterialGraph? graph = null,
        double opacity = 1.0,
        double transmission = 0.0)
    {
        _name = name;
        _baseColor = baseColor;
        _metallic = metallic;
        _roughness = roughness;
        _opacity = Math.Clamp(opacity, 0, 1);
        _transmission = Math.Clamp(transmission, 0, 1);
        _previewShape = previewShape;
        _stlPath = stlPath;
        IsReadOnly = isReadOnly;
        Graph = graph ?? MaterialGraph.CreateDefault(
            baseColor, metallic, roughness, _opacity, _transmission);
        Graph.Changed += OnGraphChanged;
        SyncInstanceValuesFromGraph();
    }

    public MaterialGraph Graph { get; }
    public bool IsReadOnly { get; }

    public string Name
    {
        get => _name;
        set => SetField(ref _name, value);
    }

    public string BaseColor
    {
        get => _baseColor;
        set
        {
            if (SetField(ref _baseColor, value))
            {
                Graph.SetParameterValue("BaseColor", value);
            }
        }
    }

    public double Metallic
    {
        get => _metallic;
        set
        {
            if (SetField(ref _metallic, Math.Clamp(value, 0, 1)))
            {
                Graph.SetParameterValue("Metallic", _metallic.ToString(CultureInfo.InvariantCulture));
            }
        }
    }

    public double Roughness
    {
        get => _roughness;
        set
        {
            if (SetField(ref _roughness, Math.Clamp(value, 0, 1)))
            {
                Graph.SetParameterValue("Roughness", _roughness.ToString(CultureInfo.InvariantCulture));
            }
        }
    }

    public double Opacity
    {
        get => _opacity;
        set
        {
            if (SetField(ref _opacity, Math.Clamp(value, 0, 1)))
            {
                Graph.SetParameterValue(
                    "Opacity", _opacity.ToString(CultureInfo.InvariantCulture));
            }
        }
    }

    public double Transmission
    {
        get => _transmission;
        set
        {
            if (SetField(ref _transmission, Math.Clamp(value, 0, 1)))
            {
                Graph.SetParameterValue(
                    "Transmission", _transmission.ToString(CultureInfo.InvariantCulture));
            }
        }
    }

    public string PreviewShape
    {
        get => _previewShape;
        set => SetField(ref _previewShape, value);
    }

    public string StlPath
    {
        get => _stlPath;
        set => SetField(ref _stlPath, value);
    }

    public event PropertyChangedEventHandler? PropertyChanged;

    private void OnGraphChanged(object? sender, EventArgs e)
    {
        SyncInstanceValuesFromGraph();
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Graph)));
    }

    private void SyncInstanceValuesFromGraph()
    {
        var color = Graph.FindParameter("BaseColor");
        if (color is not null)
        {
            SetField(ref _baseColor, color.Value, nameof(BaseColor));
        }

        var metallic = Graph.FindParameter("Metallic");
        if (metallic is not null &&
            double.TryParse(metallic.Value, NumberStyles.Float, CultureInfo.InvariantCulture, out var metallicValue) &&
            double.IsFinite(metallicValue))
        {
            SetField(ref _metallic, Math.Clamp(metallicValue, 0, 1), nameof(Metallic));
        }

        var roughness = Graph.FindParameter("Roughness");
        if (roughness is not null &&
            double.TryParse(roughness.Value, NumberStyles.Float, CultureInfo.InvariantCulture, out var roughnessValue) &&
            double.IsFinite(roughnessValue))
        {
            SetField(ref _roughness, Math.Clamp(roughnessValue, 0, 1), nameof(Roughness));
        }

        var opacity = Graph.FindParameter("Opacity");
        if (opacity is not null &&
            double.TryParse(opacity.Value, NumberStyles.Float, CultureInfo.InvariantCulture, out var opacityValue) &&
            double.IsFinite(opacityValue))
        {
            SetField(ref _opacity, Math.Clamp(opacityValue, 0, 1), nameof(Opacity));
        }

        var transmission = Graph.FindParameter("Transmission");
        if (transmission is not null &&
            double.TryParse(transmission.Value, NumberStyles.Float, CultureInfo.InvariantCulture, out var transmissionValue) &&
            double.IsFinite(transmissionValue))
        {
            SetField(
                ref _transmission, Math.Clamp(transmissionValue, 0, 1),
                nameof(Transmission));
        }
    }

    private bool SetField<T>(ref T field, T value, [CallerMemberName] string? propertyName = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value))
        {
            return false;
        }

        field = value;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
        return true;
    }
}

public sealed class AssetDocument(
    string path,
    string text,
    bool isReadOnly = false,
    MaterialDefinition? material = null) : INotifyPropertyChanged
{
    private string _text = text;
    private bool _isDirty;

    public string Path { get; } = path;
    public string Title => System.IO.Path.GetFileName(Path);
    public string TabTitle => IsDirty ? $"{Title} *" : Title;
    public bool IsReadOnly { get; } = isReadOnly;
    public bool CanEdit => !IsReadOnly;
    public MaterialDefinition? Material { get; } = material;

    public AssetDocument(string path, string text, MaterialDefinition material)
        : this(path, text, material.IsReadOnly, material)
    {
        material.PropertyChanged += OnMaterialPropertyChanged;
    }

    public string Text
    {
        get => _text;
        set
        {
            if (_text == value)
            {
                return;
            }

            _text = value;
            IsDirty = true;
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Text)));
        }
    }

    public bool IsDirty
    {
        get => _isDirty;
        private set
        {
            if (_isDirty == value)
            {
                return;
            }

            _isDirty = value;
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(IsDirty)));
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(TabTitle)));
        }
    }

    public event PropertyChangedEventHandler? PropertyChanged;

    public void MarkSaved() => IsDirty = false;

    private void OnMaterialPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        IsDirty = true;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Material)));
    }
}

public sealed record LogEntry(string Time, string Level, string Message, string Color);

public sealed class RelayCommand(Action<object?> execute, Predicate<object?>? canExecute = null) : ICommand
{
    public event EventHandler? CanExecuteChanged;

    public bool CanExecute(object? parameter) => canExecute?.Invoke(parameter) ?? true;

    public void Execute(object? parameter) => execute(parameter);

    public void Refresh() => CanExecuteChanged?.Invoke(this, EventArgs.Empty);
}
