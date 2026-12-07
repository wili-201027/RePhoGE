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

    private void ContentGrid_OnMouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (e.OriginalSource is not DependencyObject source ||
            ItemsControl.ContainerFromElement(ContentGrid, source) is not ListBoxItem item ||
            item.DataContext is not AssetEntry asset ||
            DataContext is not MainWindowViewModel viewModel)
        {
            return;
        }

        if (viewModel.OpenContentItemCommand.CanExecute(asset))
        {
            viewModel.OpenContentItemCommand.Execute(asset);
        }
    }
}
