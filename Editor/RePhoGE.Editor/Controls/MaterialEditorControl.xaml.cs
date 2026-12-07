using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Media3D;
using System.Windows.Threading;
using Microsoft.Win32;
using RePhoGE.Editor.Models;
using RePhoGE.Editor.Services;

namespace RePhoGE.Editor.Controls;

public partial class MaterialEditorControl : UserControl
{
    private readonly GeometryModel3D _previewModel = new();
    private readonly AxisAngleRotation3D _yawRotation = new(new Vector3D(0, 1, 0), 0);
    private readonly AxisAngleRotation3D _pitchRotation = new(new Vector3D(1, 0, 0), 0);
    private readonly Stopwatch _previewClock = Stopwatch.StartNew();
    private readonly DispatcherTimer _previewTimer = new() { Interval = TimeSpan.FromMilliseconds(33) };
    private MaterialDefinition? _material;
    private AssetDocument? _document;
    private string? _lastShape;
    private string? _lastStlPath;
    private bool _isRotating;
    private Point _lastMousePosition;
    private double _yaw;
    private double _pitch;

    public MaterialEditorControl()
    {
        InitializeComponent();
        DataContextChanged += OnDataContextChanged;
        Loaded += (_, _) =>
        {
            AttachDocument();
            RefreshAnimationTimer();
        };
        Unloaded += (_, _) =>
        {
            _previewTimer.Stop();
            DetachDocument();
        };
        _previewTimer.Tick += (_, _) => UpdatePreview(forceGeometry: false);
        InitializePreview();
    }

    private void InitializePreview()
    {
        var material = new MaterialGroup();
        material.Children.Add(new DiffuseMaterial(new SolidColorBrush(Colors.White)));
        material.Children.Add(new SpecularMaterial(new SolidColorBrush(Colors.White), 48));
        _previewModel.Material = material;
        _previewModel.BackMaterial = material;

        var rotation = new Transform3DGroup();
        rotation.Children.Add(new RotateTransform3D(_yawRotation));
        rotation.Children.Add(new RotateTransform3D(_pitchRotation));
        _previewModel.Transform = rotation;

        var scene = new Model3DGroup();
        scene.Children.Add(new AmbientLight(Color.FromRgb(105, 105, 105)));
        scene.Children.Add(new DirectionalLight(Colors.White, new Vector3D(-1, -2, -3)));
        scene.Children.Add(new DirectionalLight(Color.FromRgb(120, 145, 180), new Vector3D(2, 1, 2)));
        scene.Children.Add(_previewModel);
        PreviewViewport.Children.Add(new ModelVisual3D { Content = scene });
    }

    private void OnDataContextChanged(object sender, DependencyPropertyChangedEventArgs e)
    {
        DetachDocument();
        AttachDocument();
    }

    private void AttachDocument()
    {
        if (DataContext is not AssetDocument document || document.Material is null)
        {
            return;
        }

        if (ReferenceEquals(_document, document))
        {
            return;
        }

        DetachDocument();
        _document = document;
        _material = document.Material;
        _material.PropertyChanged += OnMaterialPropertyChanged;
        UpdatePreview(forceGeometry: true);
        RefreshAnimationTimer();
    }

    private void DetachDocument()
    {
        if (_material is not null)
        {
            _material.PropertyChanged -= OnMaterialPropertyChanged;
        }

        _material = null;
        _document = null;
        _previewTimer.Stop();
    }

    private void OnMaterialPropertyChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
    {
        UpdatePreview(forceGeometry:
            e.PropertyName is nameof(MaterialDefinition.PreviewShape) or nameof(MaterialDefinition.StlPath));
        if (e.PropertyName == nameof(MaterialDefinition.Graph))
        {
            RefreshAnimationTimer();
        }
    }

    private void UpdatePreview(bool forceGeometry)
    {
        if (_material is null || _document is null)
        {
            return;
        }

        MaterialPreviewResult preview;
        try
        {
            preview = MaterialGraphEvaluator.Evaluate(_material, _previewClock.Elapsed.TotalSeconds);
        }
        catch (Exception exception) when (
            exception is InvalidDataException or FormatException or OverflowException or ArgumentException)
        {
            PreviewStatus.Text = $"Preview unavailable: {exception.Message}";
            PreviewStatus.Foreground = (Brush)FindResource("RedBrush");
            return;
        }

        var baseColor = preview.BaseColor;
        ColorSwatch.Background = new SolidColorBrush(baseColor);
        var metallic = preview.Metallic;
        var specularColor = Color.FromRgb(
            (byte)(baseColor.R * metallic + 210 * (1 - metallic)),
            (byte)(baseColor.G * metallic + 218 * (1 - metallic)),
            (byte)(baseColor.B * metallic + 230 * (1 - metallic)));
        var shininess = 2 + (1 - preview.Roughness) * (1 - preview.Roughness) * 126;
        var diffuseColor = Color.FromArgb(
            (byte)Math.Round(
                preview.Opacity * (1 - 0.6 * preview.Transmission) * 255),
            baseColor.R, baseColor.G, baseColor.B);
        var modelMaterial = new MaterialGroup();
        modelMaterial.Children.Add(new DiffuseMaterial(new SolidColorBrush(diffuseColor)));
        modelMaterial.Children.Add(new SpecularMaterial(new SolidColorBrush(specularColor), shininess));
        _previewModel.Material = modelMaterial;
        _previewModel.BackMaterial = modelMaterial;

        if (!forceGeometry &&
            _material.PreviewShape == _lastShape &&
            _material.StlPath == _lastStlPath)
        {
            return;
        }

        _lastShape = _material.PreviewShape;
        _lastStlPath = _material.StlPath;
        try
        {
            _previewModel.Geometry = _material.PreviewShape == "STL"
                ? MaterialPreviewMeshFactory.LoadStl(ResolveStlPath(_material.StlPath))
                : MaterialPreviewMeshFactory.CreatePrimitive(_material.PreviewShape);
            PreviewStatus.Text = _material.PreviewShape == "STL"
                ? "Custom STL preview · drag to rotate"
                : "Drag to rotate the preview mesh";
            PreviewStatus.Foreground = (Brush)FindResource("TextMutedBrush");
        }
        catch (Exception exception) when (
            exception is IOException or UnauthorizedAccessException or InvalidDataException or ArgumentException)
        {
            _previewModel.Geometry = null;
            PreviewStatus.Text = $"Preview unavailable: {exception.Message}";
            PreviewStatus.Foreground = (Brush)FindResource("RedBrush");
        }
    }

    private void RefreshAnimationTimer()
    {
        if (!IsLoaded || _material is null || !MaterialGraphUsesTime(_material.Graph))
        {
            _previewTimer.Stop();
            return;
        }

        _previewTimer.Start();
    }

    private static bool MaterialGraphUsesTime(MaterialGraph graph)
    {
        var visited = new HashSet<string>(StringComparer.Ordinal);

        bool ReachesTime(string nodeId)
        {
            if (!visited.Add(nodeId))
            {
                return false;
            }

            var node = graph.Nodes.FirstOrDefault(value => value.Id == nodeId);
            if (node is null)
            {
                return false;
            }

            if (node.Type == "Time")
            {
                return true;
            }

            return graph.Connections
                .Where(connection => connection.TargetNodeId == nodeId)
                .Any(connection => ReachesTime(connection.SourceNodeId));
        }

        return graph.Nodes
            .Where(node => node.Type == "MaterialOutput")
            .Any(output => ReachesTime(output.Id));
    }

    private string ResolveStlPath(string stlPath)
    {
        if (string.IsNullOrWhiteSpace(stlPath))
        {
            throw new InvalidDataException("Choose an STL file to preview.");
        }

        if (Path.IsPathRooted(stlPath))
        {
            return stlPath;
        }

        var materialDirectory = Path.GetDirectoryName(_document!.Path)!;
        return Path.GetFullPath(Path.Combine(materialDirectory, stlPath));
    }

    private void ChooseStl_OnClick(object sender, RoutedEventArgs e)
    {
        if (_material is null || _document is null || _document.IsReadOnly)
        {
            return;
        }

        var dialog = new OpenFileDialog
        {
            Title = "Choose a preview STL mesh",
            Filter = "STL mesh (*.stl)|*.stl|All files (*.*)|*.*",
            CheckFileExists = true,
            Multiselect = false,
            InitialDirectory = Path.GetDirectoryName(_document.Path)
        };
        if (dialog.ShowDialog(Window.GetWindow(this)) != true)
        {
            return;
        }

        _material.StlPath = Path.GetRelativePath(Path.GetDirectoryName(_document.Path)!, dialog.FileName);
        _material.PreviewShape = "STL";
    }

    private void Preview_OnMouseLeftButtonDown(object sender, MouseButtonEventArgs e)
    {
        _isRotating = true;
        _lastMousePosition = e.GetPosition(PreviewViewport);
        PreviewViewport.CaptureMouse();
        e.Handled = true;
    }

    private void Preview_OnMouseLeftButtonUp(object sender, MouseButtonEventArgs e)
    {
        _isRotating = false;
        PreviewViewport.ReleaseMouseCapture();
    }

    private void Preview_OnMouseMove(object sender, MouseEventArgs e)
    {
        if (!_isRotating)
        {
            return;
        }

        var position = e.GetPosition(PreviewViewport);
        _yaw += (position.X - _lastMousePosition.X) * 0.7;
        _pitch = Math.Clamp(_pitch + (position.Y - _lastMousePosition.Y) * 0.7, -85, 85);
        _lastMousePosition = position;
        _yawRotation.Angle = _yaw;
        _pitchRotation.Angle = _pitch;
    }
}
