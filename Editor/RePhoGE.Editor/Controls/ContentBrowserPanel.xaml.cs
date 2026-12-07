using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using RePhoGE.Editor.Models;
using RePhoGE.Editor.ViewModels;

namespace RePhoGE.Editor.Controls;

public partial class ContentBrowserPanel : UserControl
{
    public ContentBrowserPanel()
    {
        InitializeComponent();
    }

    private void ProjectTree_OnMouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (DataContext is MainWindowViewModel viewModel &&
            ProjectTree.SelectedItem is ProjectTreeEntry entry)
        {
            viewModel.OpenProjectTreeItemCommand.Execute(entry);
            e.Handled = true;
        }
    }
}
