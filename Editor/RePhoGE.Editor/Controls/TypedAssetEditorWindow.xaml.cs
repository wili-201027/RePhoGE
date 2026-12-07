using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Media3D;
using Ellipse = System.Windows.Shapes.Ellipse;
using RePhoGE.Editor.Services;

namespace RePhoGE.Editor.Controls;

public partial class TypedAssetEditorWindow : Window
{
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNameCaseInsensitive = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase
    };

    private readonly TypedAssetFileService _fileService = new();
    private readonly TypedAssetDocument _document;

    public TypedAssetEditorWindow(string path)
    {
        _document = _fileService.Load(path);
        InitializeComponent();
        Title = $"{_document.Kind} Editor - {Path.GetFileName(path)}";
        AssetTitle.Text = Path.GetFileNameWithoutExtension(path);
        AssetSubtitle.Text = $"{_document.Kind.ToString().ToUpperInvariant()}  ·  {path}";
        SourceEditor.Text = _document.JsonText;
        SourceEditor.TextChanged += (_, _) => RefreshPreview();
        RefreshPreview();
    }

    private void RefreshPreview()
    {
        PreviewHost.Children.Clear();
        try
        {
            _fileService.ValidateJson(_document.Kind, SourceEditor.Text);
            PreviewHost.Children.Add(_document.Kind switch
            {
                TypedAssetKind.Character => BuildCharacterPreview(
                    Deserialize<CharacterBlueprintData>()),
                TypedAssetKind.Enum => BuildEnumPreview(Deserialize<EnumAssetData>()),
                TypedAssetKind.Struct => BuildStructPreview(Deserialize<StructAssetData>()),
                TypedAssetKind.Vfx => BuildVfxPreview(Deserialize<VfxAssetData>()),
                TypedAssetKind.Widget => BuildWidgetPreview(Deserialize<WidgetAssetData>()),
                _ => new TextBlock { Text = "No preview is available for this asset." }
            });
            AssetStatus.Text = "Preview updated. Save validates the complete asset schema.";
            AssetStatus.Foreground = (Brush)FindResource("TextMutedBrush");
        }
        catch (Exception exception) when (
            exception is JsonException or InvalidDataException or InvalidOperationException or ArgumentException)
        {
            AssetStatus.Text = $"Preview unavailable: {exception.Message}";
            AssetStatus.Foreground = (Brush)FindResource("RedBrush");
        }
    }

    private T Deserialize<T>() where T : class =>
        JsonSerializer.Deserialize<T>(SourceEditor.Text, JsonOptions)
        ?? throw new InvalidDataException("The asset JSON must contain an object.");

    private UIElement BuildCharacterPreview(CharacterBlueprintData character)
    {
        var layout = new Grid();
        layout.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(290) });
        layout.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        layout.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        layout.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        layout.RowDefinitions.Add(new RowDefinition { Height = new GridLength(155) });

        var title = new StackPanel { Margin = new Thickness(0, 0, 0, 10) };
        title.Children.Add(new TextBlock
        {
            Text = $"{character.Name}  ·  derives from {character.ParentClass}",
            FontSize = 14,
            FontWeight = FontWeights.SemiBold,
            Foreground = (Brush)FindResource("TextPrimaryBrush")
        });
        title.Children.Add(new TextBlock
        {
            Text = $"Controller: {character.ControllerClass}  ·  {character.Components.Count} attached components",
            FontSize = 9,
            Margin = new Thickness(0, 4, 0, 0),
            Foreground = (Brush)FindResource("TextMutedBrush")
        });
        Grid.SetColumnSpan(title, 2);
        layout.Children.Add(title);

        var tree = new TreeView
        {
            Background = (Brush)FindResource("CanvasBrush"),
            Foreground = (Brush)FindResource("TextPrimaryBrush"),
            BorderBrush = (Brush)FindResource("LineBrush"),
            Margin = new Thickness(0, 0, 10, 0),
            Padding = new Thickness(4)
        };
        var inheritance = new TreeViewItem { Header = "Class inheritance", IsExpanded = true };
        var classChain = new Stack<string>();
        var currentClass = character.ParentClass;
        while (currentClass is not null)
        {
            classChain.Push(currentClass);
            TypedAssetFileService.BuiltInParentClasses.TryGetValue(currentClass, out currentClass);
        }

        TreeViewItem? parent = inheritance;
        while (classChain.Count > 0)
        {
            var item = new TreeViewItem { Header = classChain.Pop(), IsExpanded = true };
            parent.Items.Add(item);
            parent = item;
        }

        tree.Items.Add(inheritance);
        var componentsRoot = new TreeViewItem { Header = "Attached components", IsExpanded = true };
        foreach (var component in character.Components.Where(component => component.ParentId is null))
        {
            componentsRoot.Items.Add(BuildComponentTreeItem(character.Components, component));
        }

        tree.Items.Add(componentsRoot);
        Grid.SetRow(tree, 1);
        layout.Children.Add(tree);

        var preview = new Viewport3D { ClipToBounds = true };
        preview.Camera = new PerspectiveCamera
        {
            Position = new Point3D(3, 2.3, 4),
            LookDirection = new Vector3D(-3, -1.5, -4),
            UpDirection = new Vector3D(0, 1, 0),
            FieldOfView = 40
        };
        preview.Children.Add(new ModelVisual3D { Content = CreateCharacterMannequin() });
        Grid.SetColumn(preview, 1);
        Grid.SetRow(preview, 1);
        layout.Children.Add(preview);

        var logicGrid = BuildReadOnlyGrid(
            character.Logic,
            ("Event", "Event"),
            ("Action", "Action"),
            ("Target", "Target"));
        Grid.SetColumnSpan(logicGrid, 2);
        Grid.SetRow(logicGrid, 2);
        layout.Children.Add(logicGrid);
        return layout;
    }

    private static TreeViewItem BuildComponentTreeItem(
        IReadOnlyList<CharacterComponentData> components,
        CharacterComponentData component)
    {
        var item = new TreeViewItem
        {
            Header = $"{component.Name}  ·  {component.Type}",
            IsExpanded = true
        };
        foreach (var child in components.Where(value => value.ParentId == component.Id))
        {
            item.Items.Add(BuildComponentTreeItem(components, child));
        }

        return item;
    }

    private static Model3DGroup CreateCharacterMannequin()
    {
        var model = new Model3DGroup();
        model.Children.Add(new AmbientLight(Color.FromRgb(105, 105, 105)));
        model.Children.Add(new DirectionalLight(Colors.White, new Vector3D(-1, -2, -3)));
        model.Children.Add(new DirectionalLight(Color.FromRgb(120, 145, 180), new Vector3D(2, 1, 2)));
        AddSphere(model, new Point3D(0, 1.45, 0), 0.4, Color.FromRgb(67, 144, 190));
        AddSphere(model, new Point3D(0, 2.05, 0), 0.22, Color.FromRgb(208, 170, 142));
        AddCylinder(model, new Point3D(-0.49, 1.45, 0), new Point3D(-0.78, 0.83, 0), 0.12, Color.FromRgb(67, 144, 190));
        AddCylinder(model, new Point3D(0.49, 1.45, 0), new Point3D(0.78, 0.83, 0), 0.12, Color.FromRgb(67, 144, 190));
        AddCylinder(model, new Point3D(-0.2, 1.08, 0), new Point3D(-0.24, 0.22, 0), 0.16, Color.FromRgb(48, 62, 82));
        AddCylinder(model, new Point3D(0.2, 1.08, 0), new Point3D(0.24, 0.22, 0), 0.16, Color.FromRgb(48, 62, 82));
        return model;
    }

    private static void AddSphere(Model3DGroup model, Point3D center, double radius, Color color)
    {
        const int latitudeSteps = 12;
        const int longitudeSteps = 20;
        var mesh = new MeshGeometry3D();
        for (var latitude = 0; latitude <= latitudeSteps; latitude++)
        {
            var theta = Math.PI * latitude / latitudeSteps;
            for (var longitude = 0; longitude <= longitudeSteps; longitude++)
            {
                var phi = 2 * Math.PI * longitude / longitudeSteps;
                var normal = new Vector3D(
                    Math.Sin(theta) * Math.Cos(phi),
                    Math.Cos(theta),
                    Math.Sin(theta) * Math.Sin(phi));
                mesh.Positions.Add(new Point3D(
                    center.X + normal.X * radius,
                    center.Y + normal.Y * radius,
                    center.Z + normal.Z * radius));
                mesh.Normals.Add(normal);
            }
        }

        for (var latitude = 0; latitude < latitudeSteps; latitude++)
        {
            for (var longitude = 0; longitude < longitudeSteps; longitude++)
            {
                var first = latitude * (longitudeSteps + 1) + longitude;
                var next = first + longitudeSteps + 1;
                mesh.TriangleIndices.Add(first);
                mesh.TriangleIndices.Add(next);
                mesh.TriangleIndices.Add(first + 1);
                mesh.TriangleIndices.Add(first + 1);
                mesh.TriangleIndices.Add(next);
                mesh.TriangleIndices.Add(next + 1);
            }
        }

        model.Children.Add(CreateGeometryModel(mesh, color));
    }

    private static void AddCylinder(
        Model3DGroup model,
        Point3D start,
        Point3D end,
        double radius,
        Color color)
    {
        const int segments = 16;
        var axis = end - start;
        var direction = axis;
        direction.Normalize();
        var reference = Math.Abs(direction.Y) < 0.9 ? new Vector3D(0, 1, 0) : new Vector3D(1, 0, 0);
        var side = Vector3D.CrossProduct(direction, reference);
        side.Normalize();
        var forward = Vector3D.CrossProduct(direction, side);
        forward.Normalize();
        var mesh = new MeshGeometry3D();

        for (var index = 0; index <= segments; index++)
        {
            var angle = 2 * Math.PI * index / segments;
            var offset = (side * Math.Cos(angle) + forward * Math.Sin(angle)) * radius;
            var normal = offset;
            normal.Normalize();
            mesh.Positions.Add(start + offset);
            mesh.Positions.Add(end + offset);
            mesh.Normals.Add(normal);
            mesh.Normals.Add(normal);
        }

        for (var index = 0; index < segments; index++)
        {
            var first = index * 2;
            mesh.TriangleIndices.Add(first);
            mesh.TriangleIndices.Add(first + 1);
            mesh.TriangleIndices.Add(first + 2);
            mesh.TriangleIndices.Add(first + 2);
            mesh.TriangleIndices.Add(first + 1);
            mesh.TriangleIndices.Add(first + 3);
        }

        model.Children.Add(CreateGeometryModel(mesh, color));
    }

    private static GeometryModel3D CreateGeometryModel(MeshGeometry3D mesh, Color color)
    {
        var material = new DiffuseMaterial(new SolidColorBrush(color));
        return new GeometryModel3D(mesh, material) { BackMaterial = material };
    }

    private UIElement BuildEnumPreview(EnumAssetData data)
    {
        var panel = NewPreviewPanel($"{data.Name}  ·  {data.UnderlyingType}");
        panel.Children.Add(BuildReadOnlyGrid(data.Values, ("Name", "Name"), ("Value", "Value")));
        return panel;
    }

    private UIElement BuildStructPreview(StructAssetData data)
    {
        var panel = NewPreviewPanel($"{data.Name}  ·  {data.Fields.Count} fields");
        panel.Children.Add(BuildReadOnlyGrid(
            data.Fields,
            ("Name", "Name"),
            ("Type", "Type"),
            ("DefaultValue", "Default")));
        return panel;
    }

    private UIElement BuildVfxPreview(VfxAssetData data)
    {
        var layout = new Grid();
        layout.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(290) });
        layout.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var list = BuildReadOnlyGrid(
            data.Emitters,
            ("Name", "Emitter"),
            ("Rate", "Rate / s"),
            ("Lifetime", "Lifetime"),
            ("Color", "Color"));
        layout.Children.Add(list);

        var visual = new Canvas { Background = new SolidColorBrush(Color.FromRgb(16, 18, 24)) };
        var title = new TextBlock
        {
            Text = $"{data.Name}  ·  particle preview",
            Foreground = (Brush)FindResource("TextPrimaryBrush"),
            FontWeight = FontWeights.SemiBold,
            Margin = new Thickness(14, 12, 0, 0)
        };
        visual.Children.Add(title);
        for (var emitterIndex = 0; emitterIndex < data.Emitters.Count; emitterIndex++)
        {
            var emitter = data.Emitters[emitterIndex];
            var color = ParseColor(emitter.Color);
            var count = Math.Clamp((int)Math.Ceiling(emitter.Rate), 8, 28);
            for (var index = 0; index < count; index++)
            {
                var x = 70 + (index * 37 + emitterIndex * 81) % 310;
                var y = 260 - (index * 29 % 220);
                var radius = 4 + index % 5;
                var dot = new Ellipse
                {
                    Width = radius * 2,
                    Height = radius * 2,
                    Fill = new SolidColorBrush(color),
                    Opacity = 0.35 + (index % 6) * 0.1
                };
                Canvas.SetLeft(dot, x);
                Canvas.SetTop(dot, y);
                visual.Children.Add(dot);
            }
        }

        Grid.SetColumn(visual, 1);
        layout.Children.Add(visual);
        return layout;
    }

    private UIElement BuildWidgetPreview(WidgetAssetData data)
    {
        var panel = NewPreviewPanel($"{data.Name}  ·  widget preview");
        var stage = new Border
        {
            Background = new SolidColorBrush(Color.FromRgb(24, 28, 38)),
            BorderBrush = (Brush)FindResource("LineBrush"),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(24),
            HorizontalAlignment = HorizontalAlignment.Stretch,
            VerticalAlignment = VerticalAlignment.Stretch,
            Child = BuildWidgetNode(data.Root)
        };
        panel.Children.Add(stage);
        return panel;
    }

    private FrameworkElement BuildWidgetNode(WidgetNodeData node)
    {
        if (node.Type == "Text")
        {
            return new TextBlock
            {
                Text = node.Text,
                Foreground = (Brush)FindResource("TextPrimaryBrush"),
                FontSize = 15,
                Margin = new Thickness(6)
            };
        }

        if (node.Type == "Button")
        {
            return new Button
            {
                Content = node.Text,
                Margin = new Thickness(6),
                Padding = new Thickness(12, 7, 12, 7),
                Style = (Style)FindResource("QuietButton")
            };
        }

        if (node.Type == "Image")
        {
            return new Border
            {
                Width = 54,
                Height = 54,
                Margin = new Thickness(6),
                Background = (Brush)FindResource("AccentSoftBrush"),
                Child = new TextBlock
                {
                    Text = "▧",
                    FontSize = 24,
                    Foreground = (Brush)FindResource("AccentBrush"),
                    HorizontalAlignment = HorizontalAlignment.Center,
                    VerticalAlignment = VerticalAlignment.Center
                }
            };
        }

        var children = new StackPanel
        {
            Orientation = node.Type == "Canvas" ? Orientation.Vertical : Orientation.Vertical,
            Margin = new Thickness(6)
        };
        children.Children.Add(new TextBlock
        {
            Text = $"{node.Name}  ·  {node.Type}",
            Foreground = (Brush)FindResource("TextMutedBrush"),
            FontSize = 8,
            Margin = new Thickness(0, 0, 0, 4)
        });
        foreach (var child in node.Children)
        {
            children.Children.Add(BuildWidgetNode(child));
        }

        return new Border
        {
            BorderBrush = (Brush)FindResource("LineBrush"),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(6),
            Margin = new Thickness(4),
            Child = children
        };
    }

    private StackPanel NewPreviewPanel(string heading)
    {
        var panel = new StackPanel();
        panel.Children.Add(new TextBlock
        {
            Text = heading,
            Foreground = (Brush)FindResource("TextPrimaryBrush"),
            FontSize = 14,
            FontWeight = FontWeights.SemiBold,
            Margin = new Thickness(0, 0, 0, 12)
        });
        return panel;
    }

    private static DataGrid BuildReadOnlyGrid<T>(
        IEnumerable<T> items,
        params (string Property, string Header)[] columns)
    {
        var grid = new DataGrid
        {
            ItemsSource = items,
            AutoGenerateColumns = false,
            IsReadOnly = true,
            CanUserAddRows = false,
            CanUserDeleteRows = false,
            HeadersVisibility = DataGridHeadersVisibility.Column,
            GridLinesVisibility = DataGridGridLinesVisibility.Horizontal,
            Background = Brushes.Transparent,
            Foreground = Brushes.White,
            BorderBrush = Brushes.Transparent,
            RowBackground = new SolidColorBrush(Color.FromRgb(27, 29, 39)),
            AlternatingRowBackground = new SolidColorBrush(Color.FromRgb(33, 35, 46))
        };
        foreach (var column in columns)
        {
            grid.Columns.Add(new DataGridTextColumn
            {
                Header = column.Header,
                Binding = new System.Windows.Data.Binding(column.Property),
                Width = new DataGridLength(1, DataGridLengthUnitType.Star)
            });
        }

        return grid;
    }

    private static Color ParseColor(string value) =>
        value.Length == 7 &&
        byte.TryParse(value.AsSpan(1, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var r) &&
        byte.TryParse(value.AsSpan(3, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var g) &&
        byte.TryParse(value.AsSpan(5, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var b)
            ? Color.FromRgb(r, g, b)
            : Colors.White;

    private void Save_OnClick(object sender, RoutedEventArgs e)
    {
        try
        {
            _fileService.Save(_document, SourceEditor.Text);
            SourceEditor.Text = _fileService.Load(_document.Path).JsonText;
            AssetStatus.Text = $"Saved {_document.Path}";
            AssetStatus.Foreground = (Brush)FindResource("GreenBrush");
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or InvalidDataException)
        {
            AssetStatus.Text = $"Could not save asset: {exception.Message}";
            AssetStatus.Foreground = (Brush)FindResource("RedBrush");
        }
    }
}
