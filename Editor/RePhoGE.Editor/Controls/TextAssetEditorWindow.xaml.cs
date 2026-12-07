using System.IO;
using System.Windows;
using System.Windows.Media;

namespace RePhoGE.Editor.Controls;

public partial class TextAssetEditorWindow : Window
{
    private readonly string _path;

    public TextAssetEditorWindow(string path)
    {
        InitializeComponent();
        _path = path;
        Title = $"Text Editor - {Path.GetFileName(path)}";
        DocumentTitle.Text = Path.GetFileName(path);
        DocumentPath.Text = path;
        SourceEditor.Text = File.ReadAllText(path);
    }

    private void Save_OnClick(object sender, RoutedEventArgs e)
    {
        try
        {
            File.WriteAllText(_path, SourceEditor.Text);
            StatusText.Text = $"Saved {_path}";
            StatusText.Foreground = (Brush)FindResource("GreenBrush");
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or ArgumentException)
        {
            StatusText.Text = $"Could not save file: {exception.Message}";
            StatusText.Foreground = (Brush)FindResource("RedBrush");
        }
    }
}
