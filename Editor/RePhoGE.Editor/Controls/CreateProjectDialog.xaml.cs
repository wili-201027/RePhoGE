using System.IO;
using System.Windows;
using Microsoft.Win32;

namespace RePhoGE.Editor.Controls;

public partial class CreateProjectDialog : Window
{
    public CreateProjectDialog()
    {
        InitializeComponent();
        ProjectNameInput.Text = "MyRePhoGEProject";
        ParentDirectoryInput.Text = Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
    }

    public string ProjectName => ProjectNameInput.Text.Trim();
    public string ParentDirectory => ParentDirectoryInput.Text.Trim();

    private void Browse_OnClick(object sender, RoutedEventArgs e)
    {
        var documents = Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
        var initialDirectory = Directory.Exists(ParentDirectory) ? ParentDirectory : documents;
        var dialog = new OpenFolderDialog
        {
            Title = "Choose a parent folder for the new project",
            InitialDirectory = initialDirectory,
            Multiselect = false
        };

        if (dialog.ShowDialog(this) == true)
        {
            ParentDirectoryInput.Text = dialog.FolderName;
        }
    }

    private void Create_OnClick(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrWhiteSpace(ProjectName) || string.IsNullOrWhiteSpace(ParentDirectory))
        {
            MessageBox.Show(
                this,
                "Enter a project name and choose a parent folder.",
                "Project details required",
                MessageBoxButton.OK,
                MessageBoxImage.Warning);
            return;
        }

        DialogResult = true;
    }
}
