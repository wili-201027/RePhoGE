using System.IO;
using System.Text.Json;
using RePhoGE.Editor.Models;

namespace RePhoGE.Editor.Services;

public sealed class MaterialFileService
{
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNameCaseInsensitive = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        WriteIndented = true
    };

    private static readonly HashSet<string> PreviewShapes = new(StringComparer.OrdinalIgnoreCase)
    {
        "Sphere", "Cube", "Cylinder", "Cone", "STL"
    };

    public MaterialDefinition Load(string path, bool isReadOnly)
    {
        var json = File.ReadAllText(path);
        var material = JsonSerializer.Deserialize<MaterialFileData>(json, JsonOptions);
        if (material is null ||
            material.Version is not (1 or 2) ||
            string.IsNullOrWhiteSpace(material.Name) ||
            !IsColor(material.BaseColor) ||
            !double.IsFinite(material.Metallic) ||
            material.Metallic is < 0 or > 1 ||
            !double.IsFinite(material.Roughness) ||
            material.Roughness is < 0 or > 1 ||
            !double.IsFinite(material.Opacity) ||
            material.Opacity is < 0 or > 1 ||
            !double.IsFinite(material.Transmission) ||
            material.Transmission is < 0 or > 1 ||
            string.IsNullOrWhiteSpace(material.PreviewShape) ||
            !PreviewShapes.Contains(material.PreviewShape))
        {
            throw new InvalidDataException(
                $"'{Path.GetFileName(path)}' is not a valid RePhoGE material file (expected version 1 or 2 and valid material properties).");
        }

        var graph = material.Version == 1
            ? MaterialGraph.CreateDefault(
                material.BaseColor, material.Metallic, material.Roughness,
                material.Opacity, material.Transmission)
            : LoadGraph(material.Graph);
        return new MaterialDefinition(
            material.Name,
            material.BaseColor,
            material.Metallic,
            material.Roughness,
            NormalizeShape(material.PreviewShape),
            material.StlPath ?? string.Empty,
            isReadOnly,
            graph,
            material.Opacity,
            material.Transmission);
    }

    public void Save(string path, MaterialDefinition material)
    {
        if (!IsColor(material.BaseColor))
        {
            throw new InvalidDataException("Base color must be a hexadecimal color such as #B8B8C0.");
        }

        var data = new MaterialFileData
        {
            Version = 2,
            Name = material.Name.Trim(),
            BaseColor = material.BaseColor.Trim().ToUpperInvariant(),
            Metallic = material.Metallic,
            Roughness = material.Roughness,
            Opacity = material.Opacity,
            Transmission = material.Transmission,
            PreviewShape = NormalizeShape(material.PreviewShape),
            StlPath = material.StlPath.Trim(),
            Graph = SaveGraph(material.Graph)
        };
        if (string.IsNullOrWhiteSpace(data.Name) || !PreviewShapes.Contains(data.PreviewShape))
        {
            throw new InvalidDataException("Material name and preview shape must be valid.");
        }

        File.WriteAllText(path, JsonSerializer.Serialize(data, JsonOptions));
    }

    private static bool IsColor(string? color) =>
        color is { Length: 7 } &&
        color[0] == '#' &&
        color.Skip(1).All(Uri.IsHexDigit);

    private static string NormalizeShape(string shape) =>
        PreviewShapes.First(value => value.Equals(shape, StringComparison.OrdinalIgnoreCase));

    private static MaterialGraph LoadGraph(MaterialGraphData? data)
    {
        if (data?.Nodes is null || data.Connections is null || data.Nodes.Count == 0)
        {
            throw new InvalidDataException("A version 2 material must include graph nodes and connections.");
        }

        var nodes = new List<MaterialGraphNode>();
        var nodeIds = new HashSet<string>(StringComparer.Ordinal);
        foreach (var nodeData in data.Nodes)
        {
            if (string.IsNullOrWhiteSpace(nodeData.Id) ||
                !nodeIds.Add(nodeData.Id) ||
                !double.IsFinite(nodeData.X) ||
                !double.IsFinite(nodeData.Y))
            {
                throw new InvalidDataException("The material graph contains an invalid node identity or position.");
            }

            MaterialGraphNode defaults;
            try
            {
                defaults = MaterialGraph.CreateNode(nodeData.Type, nodeData.X, nodeData.Y);
            }
            catch (ArgumentException exception)
            {
                throw new InvalidDataException($"The material graph contains an unknown node type '{nodeData.Type}'.", exception);
            }

            var valueType = string.IsNullOrWhiteSpace(nodeData.ValueType)
                ? defaults.ValueType
                : nodeData.ValueType;
            var node = new MaterialGraphNode(
                nodeData.Id,
                nodeData.Type,
                nodeData.X,
                nodeData.Y,
                nodeData.ParameterName ?? defaults.ParameterName,
                nodeData.Value ?? defaults.Value,
                defaults.ValueType,
                nodeData.InputDefaults ?? defaults.InputDefaults);
            try
            {
                node.ValueType = valueType;
                _ = MaterialGraph.Describe(node);
            }
            catch (ArgumentException exception)
            {
                throw new InvalidDataException($"Material node '{nodeData.Id}' has invalid settings.", exception);
            }

            nodes.Add(node);
        }

        if (nodes.Count(node => node.Type == "MaterialOutput") != 1)
        {
            throw new InvalidDataException("A material graph must contain exactly one Material Output node.");
        }

        var graphConnections = data.Connections
            .Select(connection => new MaterialGraphConnection(
                connection.SourceNodeId ?? string.Empty,
                connection.SourcePin ?? string.Empty,
                connection.TargetNodeId ?? string.Empty,
                connection.TargetPin ?? string.Empty))
            .ToList();
        ValidateConnections(nodes, graphConnections);
        return new MaterialGraph(nodes, graphConnections);
    }

    private static MaterialGraphData SaveGraph(MaterialGraph graph)
    {
        ValidateGraph(graph);
        return new MaterialGraphData
        {
            Nodes = graph.Nodes.Select(node => new MaterialGraphNodeData
            {
                Id = node.Id,
                Type = node.Type,
                X = node.X,
                Y = node.Y,
                ParameterName = node.ParameterName,
                Value = node.Value,
                ValueType = node.ValueType,
                InputDefaults = node.InputDefaults.ToDictionary(
                    input => input.Key,
                    input => input.Value,
                    StringComparer.Ordinal)
            }).ToList(),
            Connections = graph.Connections.Select(connection => new MaterialGraphConnectionData
            {
                SourceNodeId = connection.SourceNodeId,
                SourcePin = connection.SourcePin,
                TargetNodeId = connection.TargetNodeId,
                TargetPin = connection.TargetPin
            }).ToList()
        };
    }

    private static void ValidateGraph(MaterialGraph graph)
    {
        if (graph.Nodes.Count(node => node.Type == "MaterialOutput") != 1)
        {
            throw new InvalidDataException("A material graph must contain exactly one Material Output node.");
        }

        var nodeIds = new HashSet<string>(StringComparer.Ordinal);
        foreach (var node in graph.Nodes)
        {
            if (string.IsNullOrWhiteSpace(node.Id) ||
                !nodeIds.Add(node.Id) ||
                !double.IsFinite(node.X) ||
                !double.IsFinite(node.Y))
            {
                throw new InvalidDataException("The material graph contains an invalid node identity or position.");
            }

            try
            {
                _ = MaterialGraph.Describe(node);
            }
            catch (ArgumentException exception)
            {
                throw new InvalidDataException($"Material node '{node.Id}' has invalid settings.", exception);
            }
        }

        ValidateConnections(graph.Nodes, graph.Connections);
    }

    private static void ValidateConnections(
        IReadOnlyCollection<MaterialGraphNode> nodes,
        IReadOnlyCollection<MaterialGraphConnection> connections)
    {
        var nodesById = nodes.ToDictionary(node => node.Id, StringComparer.Ordinal);
        var occupiedInputs = new HashSet<(string NodeId, string Pin)>();
        foreach (var connection in connections)
        {
            if (!nodesById.TryGetValue(connection.SourceNodeId, out var source) ||
                !nodesById.TryGetValue(connection.TargetNodeId, out var target) ||
                !occupiedInputs.Add((connection.TargetNodeId, connection.TargetPin)))
            {
                throw new InvalidDataException("The material graph contains an invalid or duplicate connection.");
            }

            var sourcePin = MaterialGraph.Describe(source).Outputs
                .FirstOrDefault(pin => pin.Name == connection.SourcePin);
            var targetPin = MaterialGraph.Describe(target).Inputs
                .FirstOrDefault(pin => pin.Name == connection.TargetPin);
            if (sourcePin is null ||
                targetPin is null ||
                !MaterialGraph.CanConnect(sourcePin.Type, targetPin.Type))
            {
                throw new InvalidDataException("The material graph contains a connection with incompatible pins.");
            }
        }
    }

    private sealed class MaterialFileData
    {
        public int Version { get; set; }
        public string Name { get; set; } = string.Empty;
        public string BaseColor { get; set; } = string.Empty;
        public double Metallic { get; set; }
        public double Roughness { get; set; }
        public double Opacity { get; set; } = 1.0;
        public double Transmission { get; set; }
        public string PreviewShape { get; set; } = string.Empty;
        public string? StlPath { get; set; }
        public MaterialGraphData? Graph { get; set; }
    }

    private sealed class MaterialGraphData
    {
        public List<MaterialGraphNodeData>? Nodes { get; set; }
        public List<MaterialGraphConnectionData>? Connections { get; set; }
    }

    private sealed class MaterialGraphNodeData
    {
        public string Id { get; set; } = string.Empty;
        public string Type { get; set; } = string.Empty;
        public double X { get; set; }
        public double Y { get; set; }
        public string? ParameterName { get; set; }
        public string? Value { get; set; }
        public string? ValueType { get; set; }
        public Dictionary<string, string>? InputDefaults { get; set; }
    }

    private sealed class MaterialGraphConnectionData
    {
        public string? SourceNodeId { get; set; }
        public string? SourcePin { get; set; }
        public string? TargetNodeId { get; set; }
        public string? TargetPin { get; set; }
    }
}
