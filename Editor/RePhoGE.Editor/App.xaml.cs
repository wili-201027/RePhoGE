using System.Windows;
using RePhoGE.Editor.Controls;

namespace RePhoGE.Editor;

/// <summary>
/// Interaction logic for App.xaml
/// </summary>
public partial class App : Application
{
    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        if (e.Args.Any(arg => string.Equals(arg, "--widget-host",
                StringComparison.OrdinalIgnoreCase)))
        {
            var host = new WidgetHostWindow();
            MainWindow = host;
            host.Show();
            return;
        }

        var editor = new MainWindow();
        MainWindow = editor;
        editor.Show();
    }
}

