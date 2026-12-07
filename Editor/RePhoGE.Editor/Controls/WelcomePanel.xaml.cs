using System.Windows.Controls;
using System.Windows;

namespace RePhoGE.Editor.Controls;

public partial class WelcomePanel : UserControl
{
    public WelcomePanel()
    {
        InitializeComponent();
    }

    private void OpenProject_OnClick(object sender, RoutedEventArgs e)
    {
        if (Window.GetWindow(this) is MainWindow mainWindow)
        {
            mainWindow.OpenProjectFile();
        }
    }

    private void CreateProject_OnClick(object sender, RoutedEventArgs e)
    {
        if (Window.GetWindow(this) is MainWindow mainWindow)
        {
            mainWindow.CreateProject();
        }
    }
}
