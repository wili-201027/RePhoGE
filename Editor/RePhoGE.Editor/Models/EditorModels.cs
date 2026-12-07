using System.Collections.ObjectModel;
using System.ComponentModel;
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
    bool IsDirectory = false);

public sealed record LogEntry(string Time, string Level, string Message, string Color);

public sealed class RelayCommand(Action<object?> execute, Predicate<object?>? canExecute = null) : ICommand
{
    public event EventHandler? CanExecuteChanged;

    public bool CanExecute(object? parameter) => canExecute?.Invoke(parameter) ?? true;

    public void Execute(object? parameter) => execute(parameter);

    public void Refresh() => CanExecuteChanged?.Invoke(this, EventArgs.Empty);
}
