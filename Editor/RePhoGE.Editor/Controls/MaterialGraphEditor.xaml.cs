using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Runtime.CompilerServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Effects;
using System.Windows.Shapes;
using RePhoGE.Editor.Models;

namespace RePhoGE.Editor.Controls;

public partial class MaterialGraphEditor : UserControl
{
    private const double NodeWidth = 238;
    private const double HeaderHeight = 28;
    private const double SubtitleHeight = 20;
    private const double PinRowHeight = 24;
    private const double PinCenterOffset = HeaderHeight + SubtitleHeight + 4 + PinRowHeight / 2;
    private static readonly Brush SelectedNodeBrush = new SolidColorBrush(Color.FromRgb(155, 123, 255));
    private static readonly Brush SelectedWireBrush = new SolidColorBrush(Color.FromRgb(155, 123, 255));
    private static readonly Brush WireBrush = new SolidColorBrush(Color.FromRgb(89, 215, 232));

    public static readonly DependencyProperty MaterialProperty = DependencyProperty.Register(
        nameof(Material),
        typeof(MaterialDefinition),
        typeof(MaterialGraphEditor),
        new PropertyMetadata(null, OnMaterialChanged));

    private static readonly DependencyPropertyKey SelectedNodePropertyKey =
        DependencyProperty.RegisterReadOnly(
            nameof(SelectedNode),
            typeof(MaterialGraphNode),
            typeof(MaterialGraphEditor),
            new PropertyMetadata(null));

    public static readonly DependencyProperty SelectedNodeProperty = SelectedNodePropertyKey.DependencyProperty;

    private static readonly DependencyPropertyKey SelectedNodeCanChooseValueTypePropertyKey =
        DependencyProperty.RegisterReadOnly(
            nameof(SelectedNodeCanChooseValueType),
            typeof(bool),
            typeof(MaterialGraphEditor),
            new PropertyMetadata(false));

    public static readonly DependencyProperty SelectedNodeCanChooseValueTypeProperty =
        SelectedNodeCanChooseValueTypePropertyKey.DependencyProperty;

    private readonly ObservableCollection<MaterialNodeDescriptor> _nodeChoices = [];
    private readonly ObservableCollection<MaterialNodeInputEditor> _selectedInputs = [];
    private readonly Dictionary<string, Border> _nodeViews = new(StringComparer.Ordinal);
    private readonly Dictionary<string, TextBlock> _nodeTitles = new(StringComparer.Ordinal);
    private readonly Dictionary<string, TextBlock> _nodeSubtitles = new(StringComparer.Ordinal);
    private readonly List<Path> _wireViews = [];
    private readonly IReadOnlyList<MaterialNodeDescriptor> _palette = MaterialGraph.PaletteDescriptors;
    private MaterialGraph? _graph;
    private MaterialGraphNode? _dragNode;
    private MaterialGraphNode? _pendingOutputNode;
    private MaterialPinDefinition? _pendingOutputPin;
    private MaterialGraphConnection? _selectedConnection;
    private Point _dragOrigin;
    private Point _dragNodeOrigin;
    private Point _newNodePosition;

    public MaterialGraphEditor()
    {
        InitializeComponent();
        NodeChoiceList.ItemsSource = _nodeChoices;
    }

    public MaterialDefinition? Material
    {
        get => (MaterialDefinition?)GetValue(MaterialProperty);
        set => SetValue(MaterialProperty, value);
    }

    public MaterialGraphNode? SelectedNode => (MaterialGraphNode?)GetValue(SelectedNodeProperty);
    public ObservableCollection<MaterialNodeInputEditor> SelectedInputs => _selectedInputs;
    public bool SelectedNodeCanChooseValueType => (bool)GetValue(SelectedNodeCanChooseValueTypeProperty);

    private static void OnMaterialChanged(DependencyObject dependencyObject, DependencyPropertyChangedEventArgs e)
    {
        if (dependencyObject is MaterialGraphEditor editor)
        {
            editor.SetGraph((e.NewValue as MaterialDefinition)?.Graph);
        }
    }

    private void SetGraph(MaterialGraph? graph)
    {
        if (_graph is not null)
        {
            _graph.StructureChanged -= OnGraphStructureChanged;
            _graph.NodeChanged -= OnGraphNodeChanged;
        }

        _graph = graph;
        _pendingOutputNode = null;
        _pendingOutputPin = null;
        _selectedConnection = null;
        SetSelectedNode(null);
        if (_graph is not null)
        {
            _graph.StructureChanged += OnGraphStructureChanged;
            _graph.NodeChanged += OnGraphNodeChanged;
        }

        RebuildGraph();
    }

    private void OnGraphStructureChanged(object? sender, EventArgs e)
    {
        if (_graph is null)
        {
            return;
        }

        if (SelectedNode is not null && !_graph.Nodes.Contains(SelectedNode))
        {
            SetSelectedNode(null);
        }

        if (_selectedConnection is not null && !_graph.Connections.Contains(_selectedConnection))
        {
            _selectedConnection = null;
        }

        RebuildGraph();
    }

    private void OnGraphNodeChanged(MaterialGraphNode node, string propertyName)
    {
        if (propertyName is nameof(MaterialGraphNode.X) or nameof(MaterialGraphNode.Y))
        {
            PositionNode(node);
            DrawWires();
            return;
        }

        if (propertyName == nameof(MaterialGraphNode.ValueType))
        {
            RemoveIncompatibleConnections(node);
            RebuildGraph();
            if (ReferenceEquals(node, SelectedNode))
            {
                RefreshSelectedInputs();
            }

            return;
        }

        if (propertyName is nameof(MaterialGraphNode.ParameterName) or nameof(MaterialGraphNode.Value))
        {
            UpdateNodeText(node);
        }

        if (propertyName == "InputDefaults" && ReferenceEquals(node, SelectedNode))
        {
            RefreshSelectedInputs();
        }
    }

    private void RebuildGraph()
    {
        GraphCanvas.Children.Clear();
        _nodeViews.Clear();
        _nodeTitles.Clear();
        _nodeSubtitles.Clear();
        _wireViews.Clear();
        if (_graph is null)
        {
            return;
        }

        DrawWires();
        foreach (var node in _graph.Nodes)
        {
            var view = CreateNodeView(node);
            _nodeViews.Add(node.Id, view);
            GraphCanvas.Children.Add(view);
            PositionNode(node);
        }

        UpdateSelectionVisuals();
    }

    private Border CreateNodeView(MaterialGraphNode node)
    {
        var descriptor = MaterialGraph.Describe(node);
        var stack = new StackPanel();
        var header = new Border
        {
            Height = HeaderHeight,
            Background = BrushFromHex(descriptor.Color),
            CornerRadius = new CornerRadius(5, 5, 0, 0),
            Padding = new Thickness(9, 0, 7, 0),
            Child = new TextBlock
            {
                Text = descriptor.Title,
                Foreground = Brushes.White,
                FontSize = 10,
                FontWeight = FontWeights.SemiBold,
                VerticalAlignment = VerticalAlignment.Center
            }
        };
        header.MouseLeftButtonDown += (_, e) => BeginNodeDrag(node, header, e);
        header.MouseMove += (_, e) => ContinueNodeDrag(header, e);
        header.MouseLeftButtonUp += (_, e) => EndNodeDrag(header, e);
        header.MouseRightButtonDown += (_, e) => e.Handled = true;
        stack.Children.Add(header);
        _nodeTitles[node.Id] = (TextBlock)header.Child;

        var subtitle = new TextBlock
        {
            Height = SubtitleHeight,
            Margin = new Thickness(8, 2, 8, 0),
            Foreground = (Brush)FindResource("TextMutedBrush"),
            FontSize = 8,
            TextTrimming = TextTrimming.CharacterEllipsis,
            VerticalAlignment = VerticalAlignment.Center
        };
        stack.Children.Add(subtitle);
        _nodeSubtitles[node.Id] = subtitle;
        UpdateNodeText(node);

        var rows = Math.Max(descriptor.Inputs.Count, descriptor.Outputs.Count);
        var pinGrid = new Grid
        {
            Margin = new Thickness(4, 2, 4, 4),
            MinHeight = Math.Max(1, rows) * PinRowHeight
        };
        pinGrid.ColumnDefinitions.Add(new ColumnDefinition());
        pinGrid.ColumnDefinitions.Add(new ColumnDefinition());
        for (var index = 0; index < Math.Max(1, rows); index++)
        {
            pinGrid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(PinRowHeight) });
        }

        for (var index = 0; index < descriptor.Inputs.Count; index++)
        {
            var pin = descriptor.Inputs[index];
            var pinView = CreatePinView(node, pin, isOutput: false);
            Grid.SetRow(pinView, index);
            pinGrid.Children.Add(pinView);
        }

        for (var index = 0; index < descriptor.Outputs.Count; index++)
        {
            var pin = descriptor.Outputs[index];
            var pinView = CreatePinView(node, pin, isOutput: true);
            Grid.SetRow(pinView, index);
            Grid.SetColumn(pinView, 1);
            pinGrid.Children.Add(pinView);
        }

        stack.Children.Add(pinGrid);
        var border = new Border
        {
            Width = NodeWidth,
            Background = (Brush)FindResource("PanelRaisedBrush"),
            BorderBrush = BrushFromHex(descriptor.Color),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(6),
            Effect = new DropShadowEffect
            {
                Color = Color.FromRgb(0, 0, 0),
                BlurRadius = 12,
                ShadowDepth = 3,
                Opacity = 0.26
            },
            Child = stack,
            Tag = node
        };
        border.MouseLeftButtonDown += (_, e) =>
        {
            SelectNode(node);
            e.Handled = true;
        };
        border.MouseRightButtonDown += (_, e) => e.Handled = true;
        return border;
    }

    private FrameworkElement CreatePinView(
        MaterialGraphNode node,
        MaterialPinDefinition pin,
        bool isOutput)
    {
        var color = PinColor(pin.Type);
        var dot = new Ellipse
        {
            Width = 9,
            Height = 9,
            Fill = color,
            Stroke = (Brush)FindResource("PanelBrush"),
            StrokeThickness = 1,
            VerticalAlignment = VerticalAlignment.Center
        };
        var label = new TextBlock
        {
            Text = pin.Name,
            Foreground = (Brush)FindResource("TextPrimaryBrush"),
            FontSize = 8,
            VerticalAlignment = VerticalAlignment.Center,
            TextTrimming = TextTrimming.CharacterEllipsis
        };
        var row = new DockPanel
        {
            LastChildFill = true,
            Margin = new Thickness(isOutput ? 2 : 0, 0, isOutput ? 0 : 2, 0),
            ToolTip = $"{pin.Name} · {MaterialGraph.Dimensions(pin.Type)}{Environment.NewLine}{pin.Description}" +
                      (string.IsNullOrWhiteSpace(pin.DefaultValue)
                          ? string.Empty
                          : $"{Environment.NewLine}Default: {node.GetInputDefault(pin.Name, pin.DefaultValue)}")
        };

        if (isOutput)
        {
            DockPanel.SetDock(dot, Dock.Right);
            dot.Margin = new Thickness(4, 0, 0, 0);
            row.Children.Add(label);
            row.Children.Add(dot);
        }
        else
        {
            dot.Margin = new Thickness(0, 0, 4, 0);
            row.Children.Add(dot);
            row.Children.Add(label);
        }

        row.MouseLeftButtonDown += (_, e) =>
        {
            e.Handled = true;
            HandlePinClick(node, pin, isOutput);
        };
        row.MouseRightButtonDown += (_, e) => e.Handled = true;
        return row;
    }

    private void HandlePinClick(MaterialGraphNode node, MaterialPinDefinition pin, bool isOutput)
    {
        SelectNode(node);
        if (isOutput)
        {
            _pendingOutputNode = node;
            _pendingOutputPin = pin;
            GraphStatus.Text = $"Choose an input for {pin.Name} ({MaterialGraph.Dimensions(pin.Type)}).";
            return;
        }

        if (_pendingOutputNode is null || _pendingOutputPin is null || _graph is null)
        {
            GraphStatus.Text = $"Input: {pin.Name} · {MaterialGraph.Dimensions(pin.Type)}";
            return;
        }

        if (_pendingOutputNode.Id == node.Id ||
            !MaterialGraph.CanConnect(_pendingOutputPin.Type, pin.Type))
        {
            GraphStatus.Text = $"Cannot connect {MaterialGraph.Dimensions(_pendingOutputPin.Type)} to {MaterialGraph.Dimensions(pin.Type)}.";
            return;
        }

        _graph.AddConnection(new MaterialGraphConnection(
            _pendingOutputNode.Id,
            _pendingOutputPin.Name,
            node.Id,
            pin.Name));
        _pendingOutputNode = null;
        _pendingOutputPin = null;
        GraphStatus.Text = $"Connected to {pin.Name}.";
    }

    private void BeginNodeDrag(MaterialGraphNode node, Border header, MouseButtonEventArgs e)
    {
        SelectNode(node);
        _dragNode = node;
        _dragOrigin = e.GetPosition(GraphCanvas);
        _dragNodeOrigin = new Point(node.X, node.Y);
        header.CaptureMouse();
        e.Handled = true;
    }

    private void ContinueNodeDrag(Border header, MouseEventArgs e)
    {
        if (_dragNode is null || e.LeftButton != MouseButtonState.Pressed)
        {
            return;
        }

        var position = e.GetPosition(GraphCanvas);
        _dragNode.X = Math.Max(0, _dragNodeOrigin.X + position.X - _dragOrigin.X);
        _dragNode.Y = Math.Max(0, _dragNodeOrigin.Y + position.Y - _dragOrigin.Y);
    }

    private void EndNodeDrag(Border header, MouseButtonEventArgs e)
    {
        header.ReleaseMouseCapture();
        _dragNode = null;
        e.Handled = true;
    }

    private void PositionNode(MaterialGraphNode node)
    {
        if (_nodeViews.TryGetValue(node.Id, out var view))
        {
            Canvas.SetLeft(view, node.X);
            Canvas.SetTop(view, node.Y);
        }
    }

    private void DrawWires()
    {
        foreach (var wire in _wireViews)
        {
            GraphCanvas.Children.Remove(wire);
        }

        _wireViews.Clear();
        if (_graph is null)
        {
            return;
        }

        foreach (var connection in _graph.Connections)
        {
            var source = _graph.Nodes.FirstOrDefault(node => node.Id == connection.SourceNodeId);
            var target = _graph.Nodes.FirstOrDefault(node => node.Id == connection.TargetNodeId);
            if (source is null || target is null)
            {
                continue;
            }

            var sourceIndex = FindPinIndex(MaterialGraph.Describe(source).Outputs, connection.SourcePin);
            var targetIndex = FindPinIndex(MaterialGraph.Describe(target).Inputs, connection.TargetPin);
            if (sourceIndex < 0 || targetIndex < 0)
            {
                continue;
            }

            var start = new Point(source.X + NodeWidth, source.Y + PinCenterOffset + sourceIndex * PinRowHeight);
            var end = new Point(target.X, target.Y + PinCenterOffset + targetIndex * PinRowHeight);
            var handle = Math.Max(35, Math.Abs(end.X - start.X) * 0.45);
            var geometry = new PathGeometry();
            var figure = new PathFigure { StartPoint = start, IsClosed = false };
            figure.Segments.Add(new BezierSegment(
                new Point(start.X + handle, start.Y),
                new Point(end.X - handle, end.Y),
                end,
                isStroked: true));
            geometry.Figures.Add(figure);

            var path = new Path
            {
                Data = geometry,
                Stroke = Equals(connection, _selectedConnection) ? SelectedWireBrush : WireBrush,
                StrokeThickness = Equals(connection, _selectedConnection) ? 3 : 2,
                ToolTip = $"{connection.SourcePin} → {connection.TargetPin}",
                Tag = connection,
                Cursor = Cursors.Hand
            };
            path.MouseLeftButtonDown += (_, e) =>
            {
                _selectedConnection = connection;
                SetSelectedNode(null);
                GraphStatus.Text = "Connection selected · press Delete to break it.";
                DrawWires();
                e.Handled = true;
            };
            var contextMenu = new ContextMenu();
            var breakItem = new MenuItem { Header = "Break connection" };
            breakItem.Click += (_, _) => _graph?.Connections.Remove(connection);
            contextMenu.Items.Add(breakItem);
            path.ContextMenu = contextMenu;
            Panel.SetZIndex(path, 0);
            GraphCanvas.Children.Add(path);
            _wireViews.Add(path);
        }
    }

    private void RemoveIncompatibleConnections(MaterialGraphNode changedNode)
    {
        if (_graph is null)
        {
            return;
        }

        var invalidConnections = _graph.Connections
            .Where(connection =>
                connection.SourceNodeId == changedNode.Id ||
                connection.TargetNodeId == changedNode.Id)
            .Where(connection =>
            {
                var source = _graph.Nodes.FirstOrDefault(node => node.Id == connection.SourceNodeId);
                var target = _graph.Nodes.FirstOrDefault(node => node.Id == connection.TargetNodeId);
                if (source is null || target is null)
                {
                    return true;
                }

                var sourcePin = MaterialGraph.Describe(source).Outputs
                    .FirstOrDefault(pin => pin.Name == connection.SourcePin);
                var targetPin = MaterialGraph.Describe(target).Inputs
                    .FirstOrDefault(pin => pin.Name == connection.TargetPin);
                return sourcePin is null || targetPin is null ||
                       !MaterialGraph.CanConnect(sourcePin.Type, targetPin.Type);
            })
            .ToArray();

        foreach (var connection in invalidConnections)
        {
            _graph.Connections.Remove(connection);
        }

        if (invalidConnections.Length > 0)
        {
            GraphStatus.Text = $"Disconnected {invalidConnections.Length} incompatible link(s) after changing dimensions.";
        }
    }

    private static int FindPinIndex(IReadOnlyList<MaterialPinDefinition> pins, string name)
    {
        for (var index = 0; index < pins.Count; index++)
        {
            if (pins[index].Name == name)
            {
                return index;
            }
        }

        return -1;
    }

    private void SelectNode(MaterialGraphNode node)
    {
        _selectedConnection = null;
        SetSelectedNode(node);
        GraphCanvas.Focus();
        UpdateSelectionVisuals();
    }

    private void SetSelectedNode(MaterialGraphNode? node)
    {
        SetValue(SelectedNodePropertyKey, node);
        SetValue(
            SelectedNodeCanChooseValueTypePropertyKey,
            node?.Type is "Add" or "Subtract" or "Multiply" or "Divide" or "OneMinus" or "Reroute");
        RefreshSelectedInputs();
        UpdateSelectionVisuals();
    }

    private void RefreshSelectedInputs()
    {
        _selectedInputs.Clear();
        if (SelectedNode is null)
        {
            return;
        }

        foreach (var pin in MaterialGraph.Describe(SelectedNode).Inputs)
        {
            _selectedInputs.Add(new MaterialNodeInputEditor(
                SelectedNode,
                pin,
                SelectedNode.GetInputDefault(pin.Name, pin.DefaultValue)));
        }
    }

    private void UpdateSelectionVisuals()
    {
        foreach (var pair in _nodeViews)
        {
            if (pair.Value.Tag is MaterialGraphNode node)
            {
                pair.Value.BorderBrush = ReferenceEquals(node, SelectedNode)
                    ? SelectedNodeBrush
                    : BrushFromHex(MaterialGraph.Describe(node).Color);
                pair.Value.BorderThickness = new Thickness(ReferenceEquals(node, SelectedNode) ? 2 : 1);
            }
        }
    }

    private void UpdateNodeText(MaterialGraphNode node)
    {
        var descriptor = MaterialGraph.Describe(node);
        if (_nodeTitles.TryGetValue(node.Id, out var title))
        {
            title.Text = descriptor.Title;
        }

        if (_nodeSubtitles.TryGetValue(node.Id, out var subtitle))
        {
            subtitle.Text = node.Type is "ScalarParameter" or "VectorParameter"
                ? $"{node.ParameterName} = {node.Value}"
                : node.Type is "Add" or "Subtract" or "Multiply" or "Divide" or "OneMinus" or "Reroute"
                    ? node.ValueType
                    : descriptor.Category;
        }
    }

    private static Brush PinColor(MaterialValueType type) =>
        BrushFromHex(type switch
        {
            MaterialValueType.Scalar => "#E9B44C",
            MaterialValueType.Vector2 => "#45C6C8",
            MaterialValueType.Vector3 => "#55C98B",
            MaterialValueType.Vector4 => "#A58BFF",
            _ => "#FFFFFF"
        });

    private static Brush BrushFromHex(string color)
    {
        var brush = new BrushConverter().ConvertFromString(color) as Brush ?? Brushes.White;
        if (brush.CanFreeze)
        {
            brush.Freeze();
        }

        return brush;
    }

    private void GraphCanvas_OnMouseRightButtonUp(object sender, MouseButtonEventArgs e)
    {
        if (_graph is null || e.Handled || !ReferenceEquals(e.OriginalSource, GraphCanvas))
        {
            return;
        }

        _newNodePosition = e.GetPosition(GraphCanvas);
        NodePalettePopup.HorizontalOffset = _newNodePosition.X;
        NodePalettePopup.VerticalOffset = _newNodePosition.Y;
        NodeSearchBox.Clear();
        NodePalettePopup.IsOpen = true;
        NodeSearchBox.Focus();
        Keyboard.Focus(NodeSearchBox);
        e.Handled = true;
    }

    private void NodeSearchBox_OnTextChanged(object sender, TextChangedEventArgs e)
    {
        var query = NodeSearchBox.Text.Trim();
        var choices = _palette.Where(node =>
                string.IsNullOrEmpty(query) ||
                node.Title.Contains(query, StringComparison.OrdinalIgnoreCase) ||
                node.Category.Contains(query, StringComparison.OrdinalIgnoreCase) ||
                node.Description.Contains(query, StringComparison.OrdinalIgnoreCase))
            .ToArray();

        _nodeChoices.Clear();
        foreach (var choice in choices)
        {
            _nodeChoices.Add(choice);
        }

        NodeChoiceList.SelectedIndex = _nodeChoices.Count > 0 ? 0 : -1;
    }

    private void NodeSearchBox_OnPreviewKeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.Enter)
        {
            AddSelectedNode();
            e.Handled = true;
        }
        else if (e.Key == Key.Escape)
        {
            NodePalettePopup.IsOpen = false;
            e.Handled = true;
        }
        else if (e.Key == Key.Down && _nodeChoices.Count > 0)
        {
            NodeChoiceList.Focus();
            e.Handled = true;
        }
    }

    private void NodeChoiceList_OnMouseLeftButtonUp(object sender, MouseButtonEventArgs e)
    {
        if (NodeChoiceList.SelectedItem is MaterialNodeDescriptor)
        {
            AddSelectedNode();
            e.Handled = true;
        }
    }

    private void AddSelectedNode()
    {
        if (_graph is null)
        {
            return;
        }

        var descriptor = NodeChoiceList.SelectedItem as MaterialNodeDescriptor ??
                         _nodeChoices.FirstOrDefault();
        if (descriptor is null)
        {
            return;
        }

        var node = MaterialGraph.CreateNode(descriptor.Type, _newNodePosition.X, _newNodePosition.Y);
        _graph.Nodes.Add(node);
        SetSelectedNode(node);
        NodePalettePopup.IsOpen = false;
        GraphStatus.Text = $"{descriptor.Title} added.";
    }

    private void NodePalettePopup_OnClosed(object? sender, EventArgs e)
    {
        GraphCanvas.Focus();
    }

    private void GraphCanvas_OnPreviewKeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key != Key.Delete || _graph is null)
        {
            return;
        }

        if (_selectedConnection is not null)
        {
            _graph.Connections.Remove(_selectedConnection);
            _selectedConnection = null;
            GraphStatus.Text = "Connection broken.";
            e.Handled = true;
            return;
        }

        if (SelectedNode is not null)
        {
            if (SelectedNode.Type == "MaterialOutput")
            {
                GraphStatus.Text = "Material Output is required and cannot be removed.";
            }
            else
            {
                _graph.RemoveNode(SelectedNode);
                SetSelectedNode(null);
                GraphStatus.Text = "Node removed.";
            }

            e.Handled = true;
        }
    }

    public sealed class MaterialNodeInputEditor : INotifyPropertyChanged
    {
        private readonly MaterialGraphNode _node;
        private string _value;

        public MaterialNodeInputEditor(MaterialGraphNode node, MaterialPinDefinition pin, string value)
        {
            _node = node;
            Name = pin.Name;
            Type = MaterialGraph.Dimensions(pin.Type);
            Description = pin.Description;
            _value = value;
        }

        public string Name { get; }
        public string Type { get; }
        public string Description { get; }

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
                _node.SetInputDefault(Name, value);
                OnPropertyChanged();
            }
        }

        public event PropertyChangedEventHandler? PropertyChanged;

        private void OnPropertyChanged([CallerMemberName] string? propertyName = null) =>
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
    }
}
