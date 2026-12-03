using System.Windows;
using System.Windows.Controls;
using RePhoGE.Editor.Models;
using RePhoGE.Editor.ViewModels;

namespace RePhoGE.Editor.Controls;

public partial class HierarchyPanel : UserControl
{
    public HierarchyPanel()
    {
        InitializeComponent();
    }

    private void ObjectTree_OnSelectedItemChanged(object sender, RoutedPropertyChangedEventArgs<object> e)
    {
        if (DataContext is MainWindowViewModel viewModel && e.NewValue is SceneNode selected)
        {
            viewModel.SelectedObject = selected;
        }
    }
}
