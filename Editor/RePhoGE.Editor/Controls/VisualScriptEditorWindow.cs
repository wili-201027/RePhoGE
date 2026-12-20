using System.Globalization;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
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
        Title = "RePhoGE | Visual Scripting";
        Width = 1280;
        Height = 820;
        MinWidth = 900;
        MinHeight = 600;
        Background = new SolidColorBrush(Color.FromRgb(25, 27, 36));
        Foreground = Brushes.White;

        var root = new DockPanel();
        var paletteScroller = new ScrollViewer
        {
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            MaxHeight = 108
        };
        var palette = new WrapPanel { Margin = new Thickness(6) };
        foreach (var item in NodePalette)
        {
            var captured = item;
            AddToolbarButton(palette, $"+ {item.Type}", () => AddNode(captured.Type, captured.Argument));
        }

        AddToolbarButton(palette, "Save .vs", SaveGraph);
        AddToolbarButton(palette, "Load .vs", LoadGraph);
        AddToolbarButton(palette, "Load in Engine", async () => await LoadIntoRuntimeAsync());
        AddToolbarButton(palette, "Fire OnStart", async () => await FireEventAsync("OnStart"));
        AddToolbarButton(palette, "Fire OnUpdate", async () => await FireEventAsync("OnUpdate"));
        paletteScroller.Content = palette;
        DockPanel.SetDock(paletteScroller, Dock.Top);
        root.Children.Add(paletteScroller);

        var statusBorder = new Border
        {
            BorderBrush = new SolidColorBrush(Color.FromRgb(55, 59, 73)),
            BorderThickness = new Thickness(0, 1, 0, 0),
            Child = _status
        };
        DockPanel.SetDock(statusBorder, Dock.Bottom);
        root.Children.Add(statusBorder);

        var canvasScroll = new ScrollViewer
        {
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            Content = _canvas,
            Background = new SolidColorBrush(Color.FromRgb(17, 19, 27))
        };
        root.Children.Add(canvasScroll);
        Content = root;

        // A starter graph makes the execution path visible immediately.
        var start = AddNode("Event", "OnStart", 55, 70);
        var cube = AddNode("CallHost", "spawnCube", 380, 70);
        _execLinks.Add((start.Id, 0, cube.Id));
        RedrawLinks();
        _status.Text = "Drag nodes by their header. Choose an Exec Out or Value Out pin, then click a matching input.";
    }

    private static void AddToolbarButton(Panel panel, string label, Action action)
    {
        var button = new Button
        {
            Content = label,
            Margin = new Thickness(3),
            Padding = new Thickness(8, 5, 8, 5),
            Background = new SolidColorBrush(Color.FromRgb(48, 52, 67)),
            Foreground = Brushes.White,
            BorderBrush = new SolidColorBrush(Color.FromRgb(83, 90, 112))
        };
        button.Click += (_, _) => action();
        panel.Children.Add(button);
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
        var header = new Border
        {
            Height = 23,
            Background = new SolidColorBrush(Color.FromRgb(71, 62, 99)),
            Child = new TextBlock
            {
                Text = $"#{node.Id}  {type}",
                Foreground = Brushes.White,
                FontWeight = FontWeights.Bold,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(5, 0, 0, 0)
            }
        };
        body.Children.Add(header);
        var drag = new Thumb { Height = 6, Cursor = Cursors.SizeAll, Background = Brushes.Transparent };
        drag.DragDelta += (_, e) =>
        {
            node.X = Math.Max(0, node.X + e.HorizontalChange);
            node.Y = Math.Max(0, node.Y + e.VerticalChange);
            Canvas.SetLeft(node.Surface, node.X);
            Canvas.SetTop(node.Surface, node.Y);
            RedrawLinks();
        };
        body.Children.Add(drag);

        if (NeedsArgument(type))
        {
            var argumentBox = new TextBox
            {
                Text = argument,
                MinWidth = 175,
                Margin = new Thickness(0, 5, 0, 6),
                Background = new SolidColorBrush(Color.FromRgb(29, 32, 43)),
                Foreground = Brushes.White,
                BorderBrush = new SolidColorBrush(Color.FromRgb(84, 89, 107))
            };
            argumentBox.TextChanged += (_, _) => node.Argument = argumentBox.Text.Trim();
            body.Children.Add(argumentBox);
        }

        var pins = BuildPins(node);
        foreach (var pin in pins)
            body.Children.Add(pin);

        node.Surface = new Border
        {
            Width = 240,
            Child = body,
            Background = new SolidColorBrush(Color.FromRgb(43, 47, 62)),
            BorderBrush = new SolidColorBrush(Color.FromRgb(116, 103, 179)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(7)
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
        var button = new Button
        {
            Content = label,
            HorizontalContentAlignment = HorizontalAlignment.Left,
            Padding = new Thickness(5, 2, 5, 2),
            Margin = new Thickness(0, 2, 0, 2),
            Background = new SolidColorBrush(Color.FromRgb(33, 37, 49)),
            Foreground = Brushes.White,
            BorderBrush = new SolidColorBrush(Color.FromRgb(85, 91, 111))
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
        foreach (var line in _canvas.Children.OfType<System.Windows.Shapes.Line>().ToArray())
            _canvas.Children.Remove(line);

        foreach (var link in _execLinks)
            DrawLink(link.From, link.To, Brushes.MediumPurple, 0);
        foreach (var link in _dataLinks)
            DrawLink(link.From, link.To, Brushes.DeepSkyBlue, 1);
    }

    private void DrawLink(int from, int to, Brush color, int lane)
    {
        var source = _nodes.FirstOrDefault(x => x.Id == from);
        var target = _nodes.FirstOrDefault(x => x.Id == to);
        if (source?.Surface is null || target?.Surface is null)
            return;

        var line = new System.Windows.Shapes.Line
        {
            X1 = source.X + 240,
            Y1 = source.Y + 70 + lane * 8,
            X2 = target.X,
            Y2 = target.Y + 70 + lane * 8,
            Stroke = color,
            StrokeThickness = 2,
            IsHitTestVisible = false
        };
        _canvas.Children.Insert(0, line);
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
