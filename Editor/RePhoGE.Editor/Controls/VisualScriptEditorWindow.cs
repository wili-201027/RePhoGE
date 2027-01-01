using System.Globalization;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Shapes;
using Microsoft.Win32;
using RePhoGE.Editor.Services;

namespace RePhoGE.Editor.Controls;

/// <summary>
/// A small node-graph editor for the native ScriptRuntime .vs format.
/// Exec links and typed value links are serialized using the same node/exec/data
/// records that are consumed by script::Program::parse().
/// </summary>
public sealed class VisualScriptEditorWindow : Window
{
    private sealed class GraphNode
    {
        public int Id { get; init; }
        public string Type { get; init; } = "Const";
        public string Argument { get; set; } = string.Empty;
        public double X { get; set; }
        public double Y { get; set; }
        public Border? Surface { get; set; }
    }

    private readonly EngineHostService _runtime;
    private readonly Canvas _canvas = new()
    {
        Width = 2600,
        Height = 1700,
        Background = new SolidColorBrush(Color.FromRgb(17, 19, 27))
    };
    private readonly List<GraphNode> _nodes = [];
    private readonly List<(int From, int Pin, int To)> _execLinks = [];
    private readonly List<(int From, int To, int Input)> _dataLinks = [];
    private readonly TextBlock _status = new()
    {
        Foreground = Brushes.Gainsboro,
        Margin = new Thickness(10),
        TextTrimming = TextTrimming.CharacterEllipsis
    };
    private int _nextId = 1;
    private (int Node, int Pin)? _pendingExec;
    private int? _pendingDataSource;
    private string? _filePath;

    private static readonly (string Type, string Argument)[] NodePalette =
    [
        ("Event", "OnStart"), ("Event", "OnUpdate"),
        ("Const", "1"), ("GetVar", "counter"), ("SetVar", "counter"),
        ("Add", ""), ("Sub", ""), ("Mul", ""), ("Div", ""),
        ("Less", ""), ("Greater", ""), ("Equal", ""),
        ("And", ""), ("Or", ""), ("Not", ""),
        ("Branch", ""), ("Sequence", ""), ("ForLoop", "loopIndex"),
        ("CallHost", "spawnCube"), ("Print", "")
    ];

    public VisualScriptEditorWindow(EngineHostService runtime)
    {
        _runtime = runtime;
        Title = "RePhoGE Studio | Visual Scripting";
        Width = 1440;
        Height = 920;
        MinWidth = 1050;
        MinHeight = 700;
        Background = ThemeBrush("ChromeBrush", Color.FromRgb(17, 21, 30));
        Foreground = ThemeBrush("TextPrimaryBrush", Color.FromRgb(241, 241, 245));
        FontFamily = new FontFamily("Segoe UI");
        FontSize = 11;

        var root = new Grid { Background = ThemeBrush("CanvasBrush", Color.FromRgb(16, 17, 22)) };
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(54) });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(46) });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(30) });

        // Product header
        var header = new Border
        {
            Background = ThemeBrush("ChromeBrush", Color.FromRgb(23, 28, 39)),
            BorderBrush = ThemeBrush("LineBrush", Color.FromRgb(48, 51, 62)),
            BorderThickness = new Thickness(0, 0, 0, 1),
            Padding = new Thickness(16, 0, 16, 0)
        };
        var headerGrid = new Grid();
        headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var brand = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        brand.Children.Add(new Border
        {
            Width = 30,
            Height = 30,
            CornerRadius = new CornerRadius(8),
            Background = ThemeBrush("AccentGradientBrush", Color.FromRgb(127, 105, 224)),
            Child = new TextBlock
            {
                Text = "R",
                FontSize = 18,
                FontWeight = FontWeights.Bold,
                Foreground = Brushes.White,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center
            }
        });
        var productTitle = new StackPanel { Margin = new Thickness(11, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center };
        productTitle.Children.Add(new TextBlock
        {
            Text = "VISUAL SCRIPTING",
            FontSize = 10,
            FontWeight = FontWeights.Bold,
            Foreground = ThemeBrush("TextPrimaryBrush", Color.FromRgb(241, 241, 245))
        });
        productTitle.Children.Add(new TextBlock
        {
            Text = "NATIVE SCRIPT RUNTIME  /  .VS GRAPH",
            FontSize = 7,
            Margin = new Thickness(0, 3, 0, 0),
            Foreground = ThemeBrush("TextMutedBrush", Color.FromRgb(111, 116, 131))
        });
        brand.Children.Add(productTitle);
        headerGrid.Children.Add(brand);

        var headerActions = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            VerticalAlignment = VerticalAlignment.Center
        };
        headerActions.Children.Add(new TextBlock
        {
            Text = "C++ ENGINE BRIDGE",
            Foreground = ThemeBrush("CyanBrush", Color.FromRgb(89, 215, 232)),
            FontSize = 8,
            FontWeight = FontWeights.SemiBold,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(0, 0, 13, 0)
        });
        var runtimeIndicator = new Ellipse
        {
            Width = 7,
            Height = 7,
            Fill = _runtime.IsConnected
                ? ThemeBrush("GreenBrush", Color.FromRgb(94, 214, 161))
                : ThemeBrush("AmberBrush", Color.FromRgb(241, 185, 93)),
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(0, 0, 7, 0)
        };
        headerActions.Children.Add(runtimeIndicator);
        headerActions.Children.Add(new TextBlock
        {
            Text = _runtime.IsConnected ? "CONNECTED" : "RUNTIME IDLE",
            Foreground = ThemeBrush("TextSecondaryBrush", Color.FromRgb(165, 168, 181)),
            FontSize = 8,
            VerticalAlignment = VerticalAlignment.Center
        });
        Grid.SetColumn(headerActions, 1);
        headerGrid.Children.Add(headerActions);
        header.Child = headerGrid;
        Grid.SetRow(header, 0);
        root.Children.Add(header);

        // Node creation and graph actions
        var toolbar = new Border
        {
            Background = ThemeBrush("PanelRaisedBrush", Color.FromRgb(29, 32, 41)),
            BorderBrush = ThemeBrush("LineBrush", Color.FromRgb(48, 51, 62)),
            BorderThickness = new Thickness(0, 0, 0, 1),
            Padding = new Thickness(10, 4, 10, 4)
        };
        var toolbarGrid = new Grid();
        toolbarGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        toolbarGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        var paletteScroller = new ScrollViewer
        {
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Disabled,
            VerticalAlignment = VerticalAlignment.Center
        };
        var palette = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        foreach (var item in NodePalette)
        {
            var captured = item;
            AddToolbarButton(palette, $"+ {item.Type}", () => AddNode(captured.Type, captured.Argument));
        }
        paletteScroller.Content = palette;
        toolbarGrid.Children.Add(paletteScroller);

        var actionBar = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(12, 0, 0, 0)
        };
        actionBar.Children.Add(CreateActionButton("LOAD", LoadGraph));
        actionBar.Children.Add(CreateActionButton("SAVE .VS", SaveGraph, primary: true));
        actionBar.Children.Add(CreateActionButton("LOAD IN ENGINE", async () => await LoadIntoRuntimeAsync()));
        actionBar.Children.Add(CreateActionButton("FIRE START", async () => await FireEventAsync("OnStart")));
        actionBar.Children.Add(CreateActionButton("FIRE UPDATE", async () => await FireEventAsync("OnUpdate")));
        Grid.SetColumn(actionBar, 1);
        toolbarGrid.Children.Add(actionBar);
        toolbar.Child = toolbarGrid;
        Grid.SetRow(toolbar, 1);
        root.Children.Add(toolbar);

        // Graph workspace
        _canvas.Background = CreateGraphBackground();
        var canvasScroll = new ScrollViewer
        {
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            Content = _canvas,
            Background = ThemeBrush("ViewportBrush", Color.FromRgb(11, 14, 20)),
            Padding = new Thickness(14),
            CanContentScroll = false
        };
        Grid.SetRow(canvasScroll, 2);
        root.Children.Add(canvasScroll);

        // Status / guidance footer
        var statusBorder = new Border
        {
            Background = ThemeBrush("ChromeBrush", Color.FromRgb(23, 28, 39)),
            BorderBrush = ThemeBrush("LineBrush", Color.FromRgb(48, 51, 62)),
            BorderThickness = new Thickness(0, 1, 0, 0),
            Padding = new Thickness(13, 0, 13, 0)
        };
        var statusGrid = new Grid();
        statusGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        statusGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        _status.Foreground = ThemeBrush("TextSecondaryBrush", Color.FromRgb(165, 168, 181));
        _status.FontSize = 8;
        _status.Margin = new Thickness(0);
        _status.VerticalAlignment = VerticalAlignment.Center;
        statusGrid.Children.Add(_status);
        var formatLabel = new TextBlock
        {
            Text = "REPHOGE VISUAL SCRIPT  /  V1",
            Foreground = ThemeBrush("TextMutedBrush", Color.FromRgb(111, 116, 131)),
            FontSize = 7,
            VerticalAlignment = VerticalAlignment.Center
        };
        Grid.SetColumn(formatLabel, 1);
        statusGrid.Children.Add(formatLabel);
        statusBorder.Child = statusGrid;
        Grid.SetRow(statusBorder, 3);
        root.Children.Add(statusBorder);

        Content = root;

        // A starter graph makes the execution path visible immediately.
        var start = AddNode("Event", "OnStart", 55, 70);
        var cube = AddNode("CallHost", "spawnCube", 380, 70);
        _execLinks.Add((start.Id, 0, cube.Id));
        RedrawLinks();
        _status.Text = "Drag node headers to arrange the graph. Select an output pin, then its matching input pin to create a connection.";
    }

    private void AddToolbarButton(Panel panel, string label, Action action)
    {
        panel.Children.Add(CreateActionButton(label, action));
    }

    private Button CreateActionButton(string label, Action action, bool primary = false)
    {
        var button = new Button
        {
            Content = label,
            Margin = new Thickness(3, 0, 3, 0),
            Padding = new Thickness(10, 6, 10, 6),
            MinHeight = 28,
            FontSize = 8,
            FontWeight = FontWeights.SemiBold,
            Cursor = Cursors.Hand,
            ToolTip = label,
            Style = ThemeStyle(primary ? "ToolbarPrimaryButton" : "ToolbarButton")
        };
        button.Click += (_, _) => action();
        return button;
    }

    private static Brush ThemeBrush(string key, Color fallback)
    {
        try
        {
            return Application.Current?.TryFindResource(key) as Brush
                   ?? new SolidColorBrush(fallback);
        }
        catch
        {
            return new SolidColorBrush(fallback);
        }
    }

    private static Style? ThemeStyle(string key)
    {
        try
        {
            return Application.Current?.TryFindResource(key) as Style;
        }
        catch
        {
            return null;
        }
    }

    private static Brush NodeAccent(string type) =>
        type switch
        {
            "Event" => ThemeBrush("AccentBrush", Color.FromRgb(155, 123, 255)),
            "Const" or "GetVar" or "SetVar" => ThemeBrush("CyanBrush", Color.FromRgb(89, 215, 232)),
            "Branch" or "Sequence" or "ForLoop" => ThemeBrush("AmberBrush", Color.FromRgb(241, 185, 93)),
            "CallHost" or "Print" => ThemeBrush("GreenBrush", Color.FromRgb(94, 214, 161)),
            _ => new SolidColorBrush(Color.FromRgb(101, 165, 211))
        };

    private static Brush CreateGraphBackground()
    {
        var geometry = new GeometryGroup();
        const double cell = 32;
        geometry.Children.Add(new LineGeometry(new Point(cell - 0.5, 0), new Point(cell - 0.5, cell)));
        geometry.Children.Add(new LineGeometry(new Point(0, cell - 0.5), new Point(cell, cell - 0.5)));
        var pen = new Pen(new SolidColorBrush(Color.FromArgb(28, 145, 157, 184)), 1);
        var drawing = new GeometryDrawing(null, pen, geometry);
        var brush = new DrawingBrush(drawing)
        {
            TileMode = TileMode.Tile,
            Viewport = new Rect(0, 0, cell, cell),
            ViewportUnits = BrushMappingMode.Absolute,
            Viewbox = new Rect(0, 0, cell, cell),
            ViewboxUnits = BrushMappingMode.Absolute,
            Stretch = Stretch.Fill
        };
        if (brush.CanFreeze) brush.Freeze();
        return brush;
    }

    private GraphNode AddNode(string type, string argument, double? x = null, double? y = null, int? explicitId = null)
    {
        var node = new GraphNode
        {
            Id = explicitId ?? _nextId++,
            Type = type,
            Argument = argument,
            X = x ?? (45 + (_nodes.Count % 4) * 295),
            Y = y ?? (220 + (_nodes.Count / 4) * 220)
        };
        _nextId = Math.Max(_nextId, node.Id + 1);
        _nodes.Add(node);

        var body = new StackPanel { Margin = new Thickness(8) };
        var accent = NodeAccent(type);
        var header = new Thumb
        {
            Height = 29,
            Cursor = Cursors.SizeAll,
            Background = accent,
            ToolTip = "Drag to move this node"
        };
        var headerRoot = new FrameworkElementFactory(typeof(Border));
        headerRoot.SetValue(Border.BackgroundProperty, accent);
        headerRoot.SetValue(Border.CornerRadiusProperty, new CornerRadius(6, 6, 0, 0));
        headerRoot.SetValue(Border.PaddingProperty, new Thickness(9, 5, 9, 5));
        var title = new FrameworkElementFactory(typeof(TextBlock));
        title.SetValue(TextBlock.TextProperty, $"#{node.Id}   {type.ToUpperInvariant()}");
        title.SetValue(TextBlock.ForegroundProperty, Brushes.White);
        title.SetValue(TextBlock.FontWeightProperty, FontWeights.Bold);
        title.SetValue(TextBlock.FontSizeProperty, 9d);
        title.SetValue(TextBlock.VerticalAlignmentProperty, VerticalAlignment.Center);
        headerRoot.AppendChild(title);
        header.Template = new ControlTemplate(typeof(Thumb)) { VisualTree = headerRoot };
        header.DragDelta += (_, e) =>
        {
            node.X = Math.Max(0, node.X + e.HorizontalChange);
            node.Y = Math.Max(0, node.Y + e.VerticalChange);
            Canvas.SetLeft(node.Surface, node.X);
            Canvas.SetTop(node.Surface, node.Y);
            RedrawLinks();
        };
        body.Children.Add(header);

        if (NeedsArgument(type))
        {
            var argumentBox = new TextBox
            {
                Text = argument,
                MinWidth = 175,
                Margin = new Thickness(0, 7, 0, 6),
                Padding = new Thickness(7, 5, 7, 5),
                FontSize = 9,
                FontFamily = new FontFamily("Consolas"),
                Background = ThemeBrush("CanvasBrush", Color.FromRgb(16, 17, 22)),
                Foreground = ThemeBrush("TextPrimaryBrush", Color.FromRgb(241, 241, 245)),
                BorderBrush = ThemeBrush("LineBrush", Color.FromRgb(48, 51, 62)),
                CaretBrush = ThemeBrush("CyanBrush", Color.FromRgb(89, 215, 232))
            };
            argumentBox.TextChanged += (_, _) => node.Argument = argumentBox.Text.Trim();
            body.Children.Add(argumentBox);
        }

        foreach (var pin in BuildPins(node))
            body.Children.Add(pin);

        node.Surface = new Border
        {
            Width = 244,
            Child = body,
            Background = ThemeBrush("PanelRaisedBrush", Color.FromRgb(29, 32, 41)),
            BorderBrush = accent,
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(7),
            Effect = new System.Windows.Media.Effects.DropShadowEffect
            {
                Color = Color.FromRgb(0, 0, 0),
                BlurRadius = 13,
                ShadowDepth = 3,
                Opacity = 0.28
            }
        };
        Canvas.SetLeft(node.Surface, node.X);
        Canvas.SetTop(node.Surface, node.Y);
        _canvas.Children.Add(node.Surface);
        return node;
    }

    private static bool NeedsArgument(string type) =>
        type is "Event" or "Const" or "GetVar" or "SetVar" or "ForLoop" or "CallHost";

    private IEnumerable<FrameworkElement> BuildPins(GraphNode node)
    {
        if (HasExecOutput(node.Type))
        {
            var count = node.Type switch { "Branch" or "ForLoop" => 2, "Sequence" => 4, _ => 1 };
            for (var pin = 0; pin < count; pin++)
            {
                var capturedPin = pin;
                yield return PinButton($"Exec Out {pin}", () =>
                {
                    _pendingExec = (node.Id, capturedPin);
                    _pendingDataSource = null;
                    _status.Text = $"Node {node.Id} execution output {capturedPin} selected. Click Exec In on another node.";
                });
            }
        }

        if (HasDataOutput(node.Type))
        {
            yield return PinButton("Value Out", () =>
            {
                _pendingDataSource = node.Id;
                _pendingExec = null;
                _status.Text = $"Node {node.Id} value selected. Click a Value In pin on another node.";
            });
        }

        var dataInputCount = DataInputCount(node.Type);
        for (var input = 0; input < dataInputCount; input++)
        {
            var capturedInput = input;
            yield return PinButton($"Value In {input}", () => ConnectData(node.Id, capturedInput));
        }

        if (AcceptsExecInput(node.Type))
        {
            yield return PinButton("Exec In", () => ConnectExec(node.Id));
        }
    }

    private static Button PinButton(string label, Action action)
    {
        var pinColor = label.StartsWith("Exec", StringComparison.Ordinal)
            ? ThemeBrush("AccentBrush", Color.FromRgb(155, 123, 255))
            : ThemeBrush("CyanBrush", Color.FromRgb(89, 215, 232));
        var content = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        content.Children.Add(new Ellipse
        {
            Width = 7,
            Height = 7,
            Fill = pinColor,
            Stroke = ThemeBrush("LineBrush", Color.FromRgb(48, 51, 62)),
            StrokeThickness = 1,
            Margin = new Thickness(0, 0, 7, 0),
            VerticalAlignment = VerticalAlignment.Center
        });
        content.Children.Add(new TextBlock
        {
            Text = label,
            FontSize = 8,
            Foreground = ThemeBrush("TextSecondaryBrush", Color.FromRgb(165, 168, 181)),
            VerticalAlignment = VerticalAlignment.Center
        });
        var button = new Button
        {
            Content = content,
            HorizontalContentAlignment = HorizontalAlignment.Left,
            Padding = new Thickness(7, 5, 7, 5),
            Margin = new Thickness(0, 2, 0, 2),
            Background = ThemeBrush("PanelBrush", Color.FromRgb(23, 25, 32)),
            Foreground = ThemeBrush("TextPrimaryBrush", Color.FromRgb(241, 241, 245)),
            BorderBrush = ThemeBrush("LineBrush", Color.FromRgb(48, 51, 62)),
            Cursor = Cursors.Hand,
            HorizontalAlignment = HorizontalAlignment.Stretch,
            Style = ThemeStyle("QuietButton")
        };
        button.Click += (_, _) => action();
        return button;
    }

    private static bool HasExecOutput(string type) =>
        type is "Event" or "SetVar" or "Branch" or "Sequence" or "ForLoop" or "Print";

    private static bool AcceptsExecInput(string type) =>
        type is "SetVar" or "Branch" or "Sequence" or "ForLoop" or "Print";

    private static bool HasDataOutput(string type) =>
        type is "Const" or "GetVar" or "Add" or "Sub" or "Mul" or "Div" or
            "Less" or "Greater" or "Equal" or "And" or "Or" or "Not" or "CallHost";

    private static int DataInputCount(string type) =>
        type switch
        {
            "Add" or "Sub" or "Mul" or "Div" or "Less" or "Greater" or "Equal" or "And" or "Or" => 2,
            "Not" or "Branch" or "ForLoop" or "SetVar" or "Print" => 1,
            "CallHost" => 4,
            _ => 0
        };

    private void ConnectExec(int target)
    {
        if (_pendingExec is null)
        {
            _status.Text = "Select an Exec Out pin first.";
            return;
        }
        var link = (_pendingExec.Value.Node, _pendingExec.Value.Pin, target);
        if (link.Item1 == target)
        {
            _status.Text = "An execution node cannot link to itself.";
            return;
        }
        _execLinks.RemoveAll(x => x.From == link.Item1 && x.Pin == link.Item2);
        _execLinks.Add(link);
        _pendingExec = null;
        RedrawLinks();
        _status.Text = "Execution link created.";
    }

    private void ConnectData(int target, int input)
    {
        if (_pendingDataSource is null)
        {
            _status.Text = "Select a Value Out pin first.";
            return;
        }
        if (_pendingDataSource.Value == target)
        {
            _status.Text = "A data node cannot link to itself.";
            return;
        }
        _dataLinks.RemoveAll(x => x.To == target && x.Input == input);
        _dataLinks.Add((_pendingDataSource.Value, target, input));
        _pendingDataSource = null;
        RedrawLinks();
        _status.Text = "Value link created.";
    }

    private void RedrawLinks()
    {
        foreach (var path in _canvas.Children.OfType<System.Windows.Shapes.Path>().ToArray())
            _canvas.Children.Remove(path);

        foreach (var link in _execLinks)
            DrawLink(link.From, link.To, ThemeBrush("AccentBrush", Color.FromRgb(155, 123, 255)), 0);
        foreach (var link in _dataLinks)
            DrawLink(link.From, link.To, ThemeBrush("CyanBrush", Color.FromRgb(89, 215, 232)), 1);
    }

    private void DrawLink(int from, int to, Brush color, int lane)
    {
        var source = _nodes.FirstOrDefault(x => x.Id == from);
        var target = _nodes.FirstOrDefault(x => x.Id == to);
        if (source?.Surface is null || target?.Surface is null)
            return;

        var start = new Point(source.X + 244, source.Y + 78 + lane * 9);
        var end = new Point(target.X, target.Y + 78 + lane * 9);
        var handle = Math.Max(45, Math.Abs(end.X - start.X) * 0.45);
        var geometry = new PathGeometry();
        var figure = new PathFigure { StartPoint = start, IsClosed = false };
        figure.Segments.Add(new BezierSegment(
            new Point(start.X + handle, start.Y),
            new Point(end.X - handle, end.Y),
            end,
            isStroked: true));
        geometry.Figures.Add(figure);

        var wire = new System.Windows.Shapes.Path
        {
            Data = geometry,
            Stroke = color,
            StrokeThickness = 2.2,
            Opacity = 0.9,
            IsHitTestVisible = false
        };
        Panel.SetZIndex(wire, 0);
        _canvas.Children.Insert(0, wire);
    }

    private string SerializeGraph()
    {
        var text = new StringBuilder("# RePhoGE Visual Script v1\n");
        foreach (var node in _nodes.OrderBy(x => x.Id))
        {
            text.Append("node ").Append(node.Id).Append(' ').Append(node.Type);
            if (!string.IsNullOrWhiteSpace(node.Argument))
                text.Append(' ').Append(node.Argument.Replace("\r", " ").Replace("\n", " "));
            text.AppendLine();
        }

        foreach (var link in _execLinks)
            text.Append("exec ").Append(link.From).Append(' ').Append(link.Pin).Append(' ').AppendLine(link.To.ToString(CultureInfo.InvariantCulture));
        foreach (var link in _dataLinks)
            text.Append("data ").Append(link.From).Append(' ').Append(link.To).Append(' ').AppendLine(link.Input.ToString(CultureInfo.InvariantCulture));
        return text.ToString();
    }

    private void SaveGraph()
    {
        var dialog = new SaveFileDialog
        {
            Filter = "RePhoGE Visual Script (*.vs)|*.vs",
            DefaultExt = ".vs",
            FileName = System.IO.Path.GetFileName(_filePath ?? "NewVisualScript.vs")
        };
        if (dialog.ShowDialog(this) != true)
            return;

        try
        {
            System.IO.File.WriteAllText(dialog.FileName, SerializeGraph());
            _filePath = dialog.FileName;
            _status.Text = $"Saved {_filePath}";
        }
        catch (Exception exception)
        {
            _status.Text = $"Could not save graph: {exception.Message}";
        }
    }

    private void LoadGraph()
    {
        var dialog = new OpenFileDialog
        {
            Filter = "RePhoGE Visual Script (*.vs)|*.vs",
            CheckFileExists = true
        };
        if (dialog.ShowDialog(this) != true)
            return;

        try
        {
            var rawLines = System.IO.File.ReadAllLines(dialog.FileName);
            _nodes.Clear();
            _execLinks.Clear();
            _dataLinks.Clear();
            _canvas.Children.Clear();
            _nextId = 1;

            var pendingLinks = new List<string>();
            var x = 45.0;
            var y = 55.0;
            foreach (var raw in rawLines)
            {
                var parts = raw.Trim().Split(' ', StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length == 0 || parts[0].StartsWith("#", StringComparison.Ordinal))
                    continue;

                if (parts[0] == "node" && parts.Length >= 3 &&
                    int.TryParse(parts[1], NumberStyles.Integer, CultureInfo.InvariantCulture, out var id))
                {
                    var argument = parts.Length > 3 ? string.Join(" ", parts.Skip(3)) : string.Empty;
                    AddNode(parts[2], argument, x, y, id);
                    x += 285;
                    if (x > 1050) { x = 45; y += 240; }
                }
                else if (parts[0] is "exec" or "data")
                {
                    pendingLinks.Add(raw);
                }
            }

            foreach (var raw in pendingLinks)
            {
                var parts = raw.Split(' ', StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length < 4 ||
                    !int.TryParse(parts[1], out var from) ||
                    !int.TryParse(parts[2], out var second) ||
                    !int.TryParse(parts[3], out var third))
                    continue;

                if (parts[0] == "exec")
                    _execLinks.Add((from, second, third));
                else
                    _dataLinks.Add((from, second, third));
            }

            _filePath = dialog.FileName;
            RedrawLinks();
            _status.Text = $"Loaded {_filePath}";
        }
        catch (Exception exception)
        {
            _status.Text = $"Could not load graph: {exception.Message}";
        }
    }

    private async Task LoadIntoRuntimeAsync()
    {
        if (string.IsNullOrWhiteSpace(_filePath))
        {
            _status.Text = "Save the .vs file before loading it into the native runtime.";
            return;
        }

        var loaded = await _runtime.LoadVisualScriptAsync(_filePath);
        _status.Text = loaded ? "Visual script loaded into native runtime." : _runtime.Status;
    }

    private async Task FireEventAsync(string eventName)
    {
        var fired = await _runtime.FireScriptEventAsync(eventName);
        _status.Text = fired ? $"Event {eventName} executed." : _runtime.Status;
    }
}
