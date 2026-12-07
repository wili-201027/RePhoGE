using System.Collections.ObjectModel;
using System.Collections.Specialized;
using System.ComponentModel;
using System.Runtime.CompilerServices;

namespace RePhoGE.Editor.Models;

public enum MaterialValueType
{
    Scalar = 1,
    Vector2 = 2,
    Vector3 = 3,
    Vector4 = 4
}

public sealed record MaterialPinDefinition(
    string Name,
    MaterialValueType Type,
    string Description,
    string DefaultValue = "");

public sealed record MaterialNodeDescriptor(
    string Type,
    string Title,
    string Category,
    string Color,
    string Description,
    IReadOnlyList<MaterialPinDefinition> Inputs,
    IReadOnlyList<MaterialPinDefinition> Outputs);

public sealed record MaterialGraphConnection(
    string SourceNodeId,
    string SourcePin,
    string TargetNodeId,
    string TargetPin);

public sealed class MaterialGraphNode : INotifyPropertyChanged
{
    private readonly Dictionary<string, string> _inputDefaults = new(StringComparer.Ordinal);
    private double _x;
    private double _y;
    private string _parameterName;
    private string _value;
    private string _valueType;

    public MaterialGraphNode(
        string id,
        string type,
        double x,
        double y,
        string parameterName,
        string value,
        string valueType,
        IEnumerable<KeyValuePair<string, string>>? inputDefaults = null)
    {
        Id = id;
        Type = type;
        _x = x;
        _y = y;
        _parameterName = parameterName;
        _value = value;
        _valueType = valueType;
        if (inputDefaults is not null)
        {
            foreach (var input in inputDefaults)
            {
                _inputDefaults[input.Key] = input.Value;
            }
        }
    }

    public string Id { get; }
    public string Type { get; }

    public double X
    {
        get => _x;
        set => SetField(ref _x, value);
    }

    public double Y
    {
        get => _y;
        set => SetField(ref _y, value);
    }

    public string ParameterName
    {
        get => _parameterName;
        set => SetField(ref _parameterName, value);
    }

    public string Value
    {
        get => _value;
        set => SetField(ref _value, value);
    }

    public string ValueType
    {
        get => _valueType;
        set
        {
            if (_valueType == value)
            {
                return;
            }

            SetField(ref _valueType, value);

            var zero = MaterialGraph.ParseValueType(value) switch
            {
                MaterialValueType.Scalar => "0",
                MaterialValueType.Vector2 => "0, 0",
                MaterialValueType.Vector3 => "0, 0, 0",
                MaterialValueType.Vector4 => "0, 0, 0, 0",
                _ => "0"
            };
            foreach (var input in _inputDefaults.Keys.ToArray())
            {
                if (_inputDefaults[input] == "1")
                {
                    _inputDefaults[input] = OneFor(MaterialGraph.ParseValueType(value));
                }
                else if (_inputDefaults[input] is "0" or "0, 0" or "0, 0, 0" or "0, 0, 0, 0")
                {
                    _inputDefaults[input] = zero;
                }
            }

            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(InputDefaults)));
        }
    }

    public IReadOnlyDictionary<string, string> InputDefaults => _inputDefaults;

    public event PropertyChangedEventHandler? PropertyChanged;

    public string GetInputDefault(string name, string fallback)
        => _inputDefaults.TryGetValue(name, out var value) ? value : fallback;

    public void SetInputDefault(string name, string value)
    {
        if (_inputDefaults.TryGetValue(name, out var current) && current == value)
        {
            return;
        }

        _inputDefaults[name] = value;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(InputDefaults)));
    }

    private static string OneFor(MaterialValueType type) =>
        type == MaterialValueType.Scalar ? "1" :
        type == MaterialValueType.Vector2 ? "1, 1" :
        type == MaterialValueType.Vector4 ? "1, 1, 1, 1" : "1, 1, 1";

    private bool SetField<T>(ref T field, T value, [CallerMemberName] string? propertyName = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value))
        {
            return false;
        }

        field = value;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
        return true;
    }
}

public sealed class MaterialGraph
{
    public MaterialGraph(
        IEnumerable<MaterialGraphNode>? nodes = null,
        IEnumerable<MaterialGraphConnection>? connections = null)
    {
        Nodes.CollectionChanged += OnNodesChanged;
        Connections.CollectionChanged += OnConnectionsChanged;

        if (nodes is not null)
        {
            foreach (var node in nodes)
            {
                Nodes.Add(node);
            }
        }

        if (connections is not null)
        {
            foreach (var connection in connections)
            {
                Connections.Add(connection);
            }
        }

        EnsureOutputNode();
    }

    public ObservableCollection<MaterialGraphNode> Nodes { get; } = [];
    public ObservableCollection<MaterialGraphConnection> Connections { get; } = [];

    public event EventHandler? Changed;
    public event EventHandler? StructureChanged;
    public event Action<MaterialGraphNode, string>? NodeChanged;

    public static MaterialGraph CreateDefault(
        string baseColor,
        double metallic,
        double roughness,
        double opacity = 1.0,
        double transmission = 0.0)
    {
        var graph = new MaterialGraph();
        var color = CreateNode("VectorParameter", 80, 90);
        color.ParameterName = "BaseColor";
        color.Value = baseColor;
        var metal = CreateNode("ScalarParameter", 80, 230);
        metal.ParameterName = "Metallic";
        metal.Value = metallic.ToString(System.Globalization.CultureInfo.InvariantCulture);
        var rough = CreateNode("ScalarParameter", 80, 370);
        rough.ParameterName = "Roughness";
        rough.Value = roughness.ToString(System.Globalization.CultureInfo.InvariantCulture);
        var opacityNode = CreateNode("ScalarParameter", 80, 510);
        opacityNode.ParameterName = "Opacity";
        opacityNode.Value = opacity.ToString(System.Globalization.CultureInfo.InvariantCulture);
        var transmissionNode = CreateNode("ScalarParameter", 80, 650);
        transmissionNode.ParameterName = "Transmission";
        transmissionNode.Value = transmission.ToString(System.Globalization.CultureInfo.InvariantCulture);
        var output = graph.Nodes.Single(node => node.Type == "MaterialOutput");
        output.X = 650;
        output.Y = 230;

        graph.Nodes.Add(color);
        graph.Nodes.Add(metal);
        graph.Nodes.Add(rough);
        graph.Nodes.Add(opacityNode);
        graph.Nodes.Add(transmissionNode);
        graph.AddConnection(new MaterialGraphConnection(color.Id, "Value", output.Id, "Base Color"));
        graph.AddConnection(new MaterialGraphConnection(metal.Id, "Value", output.Id, "Metallic"));
        graph.AddConnection(new MaterialGraphConnection(rough.Id, "Value", output.Id, "Roughness"));
        graph.AddConnection(new MaterialGraphConnection(opacityNode.Id, "Value", output.Id, "Opacity"));
        graph.AddConnection(new MaterialGraphConnection(
            transmissionNode.Id, "Value", output.Id, "Transmission"));
        return graph;
    }

    public static MaterialGraphNode CreateNode(string type, double x, double y)
    {
        var id = Guid.NewGuid().ToString("N");
        var node = new MaterialGraphNode(id, type, x, y, string.Empty, string.Empty, "Scalar");
        switch (type)
        {
            case "MaterialOutput":
                break;
            case "ScalarParameter":
                node.ParameterName = "Scalar";
                node.Value = "0.5";
                break;
            case "VectorParameter":
                node.ParameterName = "Color";
                node.Value = "#FFFFFF";
                break;
            case "Constant":
                node.Value = "0";
                break;
            case "VectorConstant":
                node.Value = "0.5, 0.5, 0.5";
                break;
            case "Vector2Constant":
                node.Value = "0, 0";
                break;
            case "TextureCoordinate":
            case "Time":
            case "PixelNormal":
                break;
            case "Panner":
                node.SetInputDefault("Coordinate", "0, 0");
                node.SetInputDefault("Speed", "1, 1");
                node.SetInputDefault("Time", "0");
                break;
            case "Noise":
                node.SetInputDefault("Position", "0, 0, 0");
                node.SetInputDefault("Scale", "1");
                break;
            case "Add":
            case "Subtract":
            case "Multiply":
            case "Divide":
            case "Lerp":
                node.SetInputDefault("A", "0");
                node.SetInputDefault("B", "0");
                if (type == "Lerp")
                {
                    node.SetInputDefault("Alpha", "0.5");
                }
                break;
            case "Clamp":
                node.SetInputDefault("Value", "0");
                node.SetInputDefault("Min", "0");
                node.SetInputDefault("Max", "1");
                break;
            case "Fresnel":
                node.SetInputDefault("Normal", "0, 0, 1");
                node.SetInputDefault("View Direction", "0, 0, 1");
                node.SetInputDefault("Exponent", "5");
                node.SetInputDefault("Base", "0");
                break;
            case "OneMinus":
                node.SetInputDefault("A", "0");
                break;
            case "Reroute":
                node.ValueType = "Vector3";
                node.SetInputDefault("Input", "0, 0, 0");
                break;
            default:
                throw new ArgumentException($"Unknown material node type '{type}'.", nameof(type));
        }

        node.X = x;
        node.Y = y;
        return node;
    }

    public static MaterialNodeDescriptor Describe(MaterialGraphNode node)
    {
        var scalar = MaterialValueType.Scalar;
        var vector2 = MaterialValueType.Vector2;
        var vector3 = MaterialValueType.Vector3;
        var type = ParseValueType(node.ValueType);
        return node.Type switch
        {
            "MaterialOutput" => Descriptor(node, "Material Output", "Output", "#D57BFF",
                "The final surface properties for this material.",
                [
                    Pin("Base Color", vector3, "Surface base color."),
                    Pin("Metallic", scalar, "Metallic response from 0 (dielectric) to 1 (metal)."),
                    Pin("Roughness", scalar, "Surface roughness from 0 (smooth) to 1 (rough)."),
                    Pin("Opacity", scalar, "Surface opacity from 0 (transparent) to 1 (opaque)."),
                    Pin("Transmission", scalar, "Fraction of light transmitted through the surface.")
                ], []),
            "ScalarParameter" => Descriptor(node, "Scalar Parameter", "Parameters", "#55C98B",
                "An editable scalar material-instance variable.",
                [], [Pin("Value", scalar, "Single numeric value.")]),
            "VectorParameter" => Descriptor(node, "Vector Parameter", "Parameters", "#55C98B",
                "An editable RGB material-instance variable.",
                [], [Pin("Value", vector3, "Three color components.")]),
            "Constant" => Descriptor(node, "Constant", "Inputs", "#65B7D8",
                "A fixed scalar value.",
                [], [Pin("Value", scalar, "Single numeric value.")]),
            "VectorConstant" => Descriptor(node, "Vector Constant", "Inputs", "#65B7D8",
                "A fixed three-component vector.",
                [], [Pin("Value", vector3, "Three numeric components.")]),
            "Vector2Constant" => Descriptor(node, "Vector2 Constant", "Inputs", "#65B7D8",
                "A fixed two-component vector, useful for UV coordinates and panner speeds.",
                [], [Pin("Value", vector2, "Two numeric components.")]),
            "TextureCoordinate" => Descriptor(node, "Texture Coordinate", "Coordinates", "#42C5C5",
                "Mesh UV coordinates. UVs have two components.",
                [], [Pin("UV", vector2, "Two-dimensional texture coordinates.")]),
            "Time" => Descriptor(node, "Time", "Coordinates", "#E6A94A",
                "Elapsed preview time in seconds.",
                [], [Pin("Time", scalar, "Single numeric value in seconds.")]),
            "PixelNormal" => Descriptor(node, "Pixel Normal", "Coordinates", "#42C5C5",
                "Surface normal in tangent space. Normals have three components.",
                [], [Pin("Normal", vector3, "Three-dimensional normalized direction.")]),
            "Panner" => Descriptor(node, "Panner", "Coordinates", "#42C5C5",
                "Offsets UV coordinates by speed multiplied by time.",
                [
                    Pin("Coordinate", vector2, "Input UV coordinates.", "0, 0"),
                    Pin("Speed", vector2, "U and V scrolling speed.", "1, 1"),
                    Pin("Time", scalar, "Elapsed time in seconds.", "0")
                ], [Pin("UV", vector2, "Panned two-dimensional texture coordinates.")]),
            "Noise" => Descriptor(node, "Noise", "Procedural", "#9B7BFF",
                "Deterministic smooth three-dimensional value noise.",
                [
                    Pin("Position", vector3, "Position used to sample the noise.", "0, 0, 0"),
                    Pin("Scale", scalar, "Frequency multiplier.", "1")
                ], [Pin("Value", scalar, "Noise value from 0 to 1.")]),
            "Add" => MathDescriptor(node, "Add", type),
            "Subtract" => MathDescriptor(node, "Subtract", type),
            "Multiply" => MathDescriptor(node, "Multiply", type),
            "Divide" => MathDescriptor(node, "Divide", type),
            "Lerp" => Descriptor(node, $"Lerp ({type})", "Math", "#658AE5",
                "Blends two values component by component using a scalar alpha.",
                [
                    Pin("A", type, "Value at alpha zero.", ZeroFor(type)),
                    Pin("B", type, "Value at alpha one.", ZeroFor(type)),
                    Pin("Alpha", scalar, "Blend amount; values outside 0-1 extrapolate.", "0.5")
                ], [Pin("Result", type, "Interpolated value.")]),
            "Clamp" => Descriptor(node, $"Clamp ({type})", "Math", "#658AE5",
                "Restricts each component to the supplied minimum and maximum.",
                [
                    Pin("Value", type, "Input value.", ZeroFor(type)),
                    Pin("Min", type, "Minimum component value.", ZeroFor(type)),
                    Pin("Max", type, "Maximum component value.", OneFor(type))
                ], [Pin("Result", type, "Clamped value.")]),
            "Fresnel" => Descriptor(node, "Fresnel", "Surface", "#E6A94A",
                "Approximates edge reflectance from the surface normal and view direction.",
                [
                    Pin("Normal", vector3, "Surface normal.", "0, 0, 1"),
                    Pin("View Direction", vector3, "Direction toward the viewer.", "0, 0, 1"),
                    Pin("Exponent", scalar, "Controls the width of the edge response.", "5"),
                    Pin("Base", scalar, "Minimum response facing the viewer.", "0")
                ], [Pin("Value", scalar, "Edge response from the base toward one.")]),
            "OneMinus" => Descriptor(node, $"One Minus ({type})", "Math", "#658AE5",
                "Subtracts the input from one, component by component.",
                [Pin("A", type, "Input value.", ZeroFor(type))],
                [Pin("Result", type, "One minus the input.")]),
            "Reroute" => Descriptor(node, $"Reroute ({type})", "Utility", "#7D8492",
                "A layout-only wire reroute that preserves the connected value.",
                [Pin("Input", type, "Value passed through the node.", ZeroFor(type))],
                [Pin("Output", type, "The same value as the input.")]),
            _ => throw new ArgumentException($"Unknown material node type '{node.Type}'.", nameof(node))
        };
    }

    public static IReadOnlyList<MaterialNodeDescriptor> PaletteDescriptors { get; } =
    new[]
    {
        "ScalarParameter", "VectorParameter", "Constant", "VectorConstant",
        "Vector2Constant",
        "TextureCoordinate", "Time", "PixelNormal", "Panner", "Noise",
        "Add", "Subtract", "Multiply", "Divide", "Lerp", "Clamp", "Fresnel",
        "OneMinus", "Reroute"
    }
    .Select(type => Describe(CreateNode(type, 0, 0)))
    .ToArray();

    public static MaterialValueType ParseValueType(string valueType)
    {
        if (Enum.TryParse<MaterialValueType>(valueType, ignoreCase: true, out var type) &&
            Enum.IsDefined(type))
        {
            return type;
        }

        throw new ArgumentException($"Unknown material value type '{valueType}'.", nameof(valueType));
    }

    public static string Dimensions(MaterialValueType type) =>
        type switch
        {
            MaterialValueType.Scalar => "Scalar (1D)",
            MaterialValueType.Vector2 => "Vector2 (2D)",
            MaterialValueType.Vector3 => "Vector3 (3D)",
            MaterialValueType.Vector4 => "Vector4 (4D)",
            _ => type.ToString()
        };

    public static bool CanConnect(MaterialValueType source, MaterialValueType target) =>
        source == target ||
        source == MaterialValueType.Scalar && target == MaterialValueType.Vector3 ||
        source == MaterialValueType.Vector2 && target == MaterialValueType.Vector3;

    public void AddConnection(MaterialGraphConnection connection)
    {
        foreach (var existing in Connections
                     .Where(value => value.TargetNodeId == connection.TargetNodeId &&
                                     value.TargetPin == connection.TargetPin)
                     .ToArray())
        {
            Connections.Remove(existing);
        }

        Connections.Add(connection);
    }

    public void RemoveNode(MaterialGraphNode node)
    {
        if (node.Type == "MaterialOutput")
        {
            return;
        }

        Nodes.Remove(node);
        foreach (var connection in Connections
                     .Where(value => value.SourceNodeId == node.Id || value.TargetNodeId == node.Id)
                     .ToArray())
        {
            Connections.Remove(connection);
        }
    }

    public void EnsureOutputNode()
    {
        if (!Nodes.Any(node => node.Type == "MaterialOutput"))
        {
            Nodes.Add(CreateNode("MaterialOutput", 650, 230));
        }
    }

    public MaterialGraphNode? FindParameter(string name) =>
        Nodes.FirstOrDefault(node =>
            (node.Type is "ScalarParameter" or "VectorParameter") &&
            node.ParameterName.Equals(name, StringComparison.OrdinalIgnoreCase));

    public void SetParameterValue(string name, string value)
    {
        var node = FindParameter(name);
        if (node is not null)
        {
            node.Value = value;
        }
    }

    private static MaterialNodeDescriptor MathDescriptor(
        MaterialGraphNode node,
        string name,
        MaterialValueType type) =>
        Descriptor(node, $"{name} ({type})", "Math", "#658AE5",
            $"{name} operates component by component on matching input dimensions.",
            [
                Pin("A", type, "First math input.", ZeroFor(type)),
                Pin("B", type, "Second math input.", ZeroFor(type))
            ], [Pin("Result", type, "Math result.")]);

    private static MaterialNodeDescriptor Descriptor(
        MaterialGraphNode node,
        string title,
        string category,
        string color,
        string description,
        IReadOnlyList<MaterialPinDefinition> inputs,
        IReadOnlyList<MaterialPinDefinition> outputs)
        => new(node.Type, title, category, color, description, inputs, outputs);

    private static MaterialPinDefinition Pin(
        string name,
        MaterialValueType type,
        string description,
        string defaultValue = "")
        => new(name, type, description, defaultValue);

    private static string ZeroFor(MaterialValueType type) =>
        type == MaterialValueType.Scalar ? "0" :
        type == MaterialValueType.Vector2 ? "0, 0" :
        type == MaterialValueType.Vector4 ? "0, 0, 0, 0" : "0, 0, 0";

    private static string OneFor(MaterialValueType type) =>
        type == MaterialValueType.Scalar ? "1" :
        type == MaterialValueType.Vector2 ? "1, 1" :
        type == MaterialValueType.Vector4 ? "1, 1, 1, 1" : "1, 1, 1";

    private void OnNodesChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        if (e.OldItems is not null)
        {
            foreach (MaterialGraphNode node in e.OldItems)
            {
                node.PropertyChanged -= OnNodePropertyChanged;
            }
        }

        if (e.NewItems is not null)
        {
            foreach (MaterialGraphNode node in e.NewItems)
            {
                node.PropertyChanged += OnNodePropertyChanged;
            }
        }

        StructureChanged?.Invoke(this, EventArgs.Empty);
        Changed?.Invoke(this, EventArgs.Empty);
    }

    private void OnConnectionsChanged(object? sender, NotifyCollectionChangedEventArgs e)
    {
        StructureChanged?.Invoke(this, EventArgs.Empty);
        Changed?.Invoke(this, EventArgs.Empty);
    }

    private void OnNodePropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (sender is MaterialGraphNode node)
        {
            NodeChanged?.Invoke(node, e.PropertyName ?? string.Empty);
        }

        Changed?.Invoke(this, EventArgs.Empty);
    }
}
