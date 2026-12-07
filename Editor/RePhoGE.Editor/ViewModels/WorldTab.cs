using System.ComponentModel;
using System.Runtime.CompilerServices;
using RePhoGE.Editor.Models;
using RePhoGE.Editor.Services;

namespace RePhoGE.Editor.ViewModels;

public sealed class WorldTab(WorldDocument document, SceneNode root) : INotifyPropertyChanged
{
    private bool _isDirty;

    public WorldDocument Document { get; } = document;
    public SceneNode Root { get; } = root;
    public string Path => Document.Path;
    public string FileName => System.IO.Path.GetFileName(Path);
    public string SceneName => Root.Name;
    public int SceneObjectCount => Root.Children.Count;
    public bool IsSceneOpen => true;
    public string SelectionLabel => "World data loaded";
    public string TabTitle => IsDirty ? $"{FileName} *" : FileName;

    public bool IsDirty
    {
        get => _isDirty;
        set
        {
            if (_isDirty == value)
            {
                return;
            }

            _isDirty = value;
            OnPropertyChanged();
            OnPropertyChanged(nameof(TabTitle));
        }
    }

    public event PropertyChangedEventHandler? PropertyChanged;

    private void OnPropertyChanged([CallerMemberName] string? propertyName = null) =>
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
}
