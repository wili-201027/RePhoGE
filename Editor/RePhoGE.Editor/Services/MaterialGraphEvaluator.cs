using System.Globalization;
using System.IO;
using System.Windows.Media;
using RePhoGE.Editor.Models;

namespace RePhoGE.Editor.Services;

public readonly record struct MaterialGraphValue(
    MaterialValueType Type,
    double X,
    double Y = 0,
    double Z = 0,
    double W = 0);

public sealed record MaterialPreviewResult(
    Color BaseColor,
    double Metallic,
    double Roughness,
    double Opacity,
    double Transmission);

public static class MaterialGraphEvaluator
{
    public static MaterialPreviewResult Evaluate(MaterialDefinition material, double timeSeconds)
    {
        var outputs = material.Graph.Nodes.Where(node => node.Type == "MaterialOutput").ToArray();
        if (outputs.Length != 1)
        {
            throw new InvalidDataException("A material graph must contain exactly one Material Output node.");
        }

        var context = new EvaluationContext(material, timeSeconds);
        var output = outputs[0];
        var baseColor = context.EvaluateInput(
            output,
            "Base Color",
            Parse(MaterialValueType.Vector3, material.BaseColor));
        var metallic = context.EvaluateInput(output, "Metallic", Scalar(material.Metallic));
        var roughness = context.EvaluateInput(output, "Roughness", Scalar(material.Roughness));
        var opacity = context.EvaluateInput(output, "Opacity", Scalar(material.Opacity));
        var transmission = context.EvaluateInput(
            output, "Transmission", Scalar(material.Transmission));
        return new MaterialPreviewResult(
            Color.FromRgb(ToByte(baseColor.X), ToByte(baseColor.Y), ToByte(baseColor.Z)),
            Math.Clamp(metallic.X, 0, 1),
            Math.Clamp(roughness.X, 0, 1),
            Math.Clamp(opacity.X, 0, 1),
            Math.Clamp(transmission.X, 0, 1));
    }

    private static MaterialGraphValue Scalar(double value) => new(MaterialValueType.Scalar, value);

    private static MaterialGraphValue Vector2(double x, double y) =>
        new(MaterialValueType.Vector2, x, y);

    private static MaterialGraphValue Vector3(double x, double y, double z) =>
        new(MaterialValueType.Vector3, x, y, z);

    private static MaterialGraphValue Vector4(double x, double y, double z, double w) =>
        new(MaterialValueType.Vector4, x, y, z, w);

    private static byte ToByte(double value) =>
        (byte)Math.Clamp(Math.Round(value * 255), 0, 255);

    private static MaterialGraphValue Parse(MaterialValueType type, string text)
    {
        if (type == MaterialValueType.Vector3 && text.StartsWith('#'))
        {
            if (text.Length != 7 ||
                !byte.TryParse(text.AsSpan(1, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var red) ||
                !byte.TryParse(text.AsSpan(3, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var green) ||
                !byte.TryParse(text.AsSpan(5, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out var blue))
            {
                throw new InvalidDataException($"'{text}' is not a valid RGB color.");
            }

            return Vector3(red / 255d, green / 255d, blue / 255d);
        }

        var components = text.Split(
            [',', ' ', '\t', '\r', '\n'],
            StringSplitOptions.RemoveEmptyEntries);
        var requiredComponents = (int)type;
        if (components.Length != requiredComponents)
        {
            throw new InvalidDataException(
                $"Expected {requiredComponents} component(s) for {MaterialGraph.Dimensions(type)}.");
        }

        var values = new double[requiredComponents];
        for (var index = 0; index < components.Length; index++)
        {
            if (!double.TryParse(components[index], NumberStyles.Float, CultureInfo.InvariantCulture, out values[index]) ||
                !double.IsFinite(values[index]))
            {
                throw new InvalidDataException($"'{components[index]}' is not a finite material value.");
            }
        }

        return type switch
        {
            MaterialValueType.Scalar => Scalar(values[0]),
            MaterialValueType.Vector2 => Vector2(values[0], values[1]),
            MaterialValueType.Vector3 => Vector3(values[0], values[1], values[2]),
            MaterialValueType.Vector4 => Vector4(values[0], values[1], values[2], values[3]),
            _ => throw new InvalidDataException($"Unsupported material value type '{type}'.")
        };
    }

    private sealed class EvaluationContext(MaterialDefinition material, double timeSeconds)
    {
        private readonly Dictionary<(string NodeId, string Pin), MaterialGraphValue> _cache = [];
        private readonly HashSet<(string NodeId, string Pin)> _active = [];

        public MaterialGraphValue EvaluateInput(
            MaterialGraphNode node,
            string inputName,
            MaterialGraphValue fallback)
        {
            var descriptor = MaterialGraph.Describe(node);
            var input = descriptor.Inputs.FirstOrDefault(pin => pin.Name == inputName);
            if (input is null)
            {
                throw new InvalidDataException($"Node '{descriptor.Title}' has no input named '{inputName}'.");
            }

            var connection = material.Graph.Connections.FirstOrDefault(link =>
                link.TargetNodeId == node.Id && link.TargetPin == inputName);
            if (connection is null)
            {
                var defaultValue = node.GetInputDefault(inputName, input.DefaultValue);
                return string.IsNullOrWhiteSpace(defaultValue)
                    ? Convert(fallback, input.Type)
                    : Parse(input.Type, defaultValue);
            }

            var value = EvaluateOutput(connection.SourceNodeId, connection.SourcePin);
            return Convert(value, input.Type);
        }

        private MaterialGraphValue EvaluateOutput(string nodeId, string pinName)
        {
            var key = (nodeId, pinName);
            if (_cache.TryGetValue(key, out var cached))
            {
                return cached;
            }

            if (!_active.Add(key))
            {
                throw new InvalidDataException("The material graph contains a cycle.");
            }

            try
            {
                var node = material.Graph.Nodes.FirstOrDefault(value => value.Id == nodeId)
                    ?? throw new InvalidDataException($"Material node '{nodeId}' does not exist.");
                var descriptor = MaterialGraph.Describe(node);
                if (!descriptor.Outputs.Any(pin => pin.Name == pinName))
                {
                    throw new InvalidDataException($"Node '{descriptor.Title}' has no output named '{pinName}'.");
                }

                var value = EvaluateNode(node, pinName);
                _cache[key] = value;
                return value;
            }
            finally
            {
                _active.Remove(key);
            }
        }

        private MaterialGraphValue EvaluateNode(MaterialGraphNode node, string outputPin)
        {
            switch (node.Type)
            {
                case "ScalarParameter":
                case "Constant":
                    return Parse(MaterialValueType.Scalar, node.Value);
                case "VectorParameter":
                case "VectorConstant":
                    return Parse(MaterialValueType.Vector3, node.Value);
                case "Vector2Constant":
                    return Parse(MaterialValueType.Vector2, node.Value);
                case "TextureCoordinate":
                    return Vector2(0, 0);
                case "Time":
                    return Scalar(timeSeconds);
                case "PixelNormal":
                    return Vector3(0, 0, 1);
                case "Panner":
                {
                    var coordinate = EvaluateInput(node, "Coordinate", Vector2(0, 0));
                    var speed = EvaluateInput(node, "Speed", Vector2(1, 1));
                    var time = EvaluateInput(node, "Time", Scalar(0));
                    return Vector2(
                        coordinate.X + speed.X * time.X,
                        coordinate.Y + speed.Y * time.X);
                }
                case "Noise":
                {
                    var position = EvaluateInput(node, "Position", Vector3(0, 0, 0));
                    var scale = EvaluateInput(node, "Scale", Scalar(1));
                    return Scalar(ValueNoise(
                        position.X * scale.X,
                        position.Y * scale.X,
                        position.Z * scale.X));
                }
                case "Add":
                case "Subtract":
                case "Multiply":
                case "Divide":
                {
                    var type = MaterialGraph.ParseValueType(node.ValueType);
                    var a = EvaluateInput(node, "A", Parse(type, node.GetInputDefault("A", ZeroFor(type))));
                    var b = EvaluateInput(node, "B", Parse(type, node.GetInputDefault("B", ZeroFor(type))));
                    return ApplyBinary(node.Type, a, b);
                }
                case "Lerp":
                {
                    var type = MaterialGraph.ParseValueType(node.ValueType);
                    var a = EvaluateInput(node, "A", Parse(type, ZeroFor(type)));
                    var b = EvaluateInput(node, "B", Parse(type, ZeroFor(type)));
                    var alpha = EvaluateInput(node, "Alpha", Scalar(0.5));
                    return Combine(a, b, (left, right) =>
                        left + (right - left) * alpha.X);
                }
                case "Clamp":
                {
                    var type = MaterialGraph.ParseValueType(node.ValueType);
                    var value = EvaluateInput(node, "Value", Parse(type, ZeroFor(type)));
                    var minimum = EvaluateInput(node, "Min", Parse(type, ZeroFor(type)));
                    var maximum = EvaluateInput(
                        node, "Max", Parse(type, OneFor(type)));
                    return ClampComponents(value, minimum, maximum);
                }
                case "Fresnel":
                {
                    var normal = EvaluateInput(node, "Normal", Vector3(0, 0, 1));
                    var view = EvaluateInput(node, "View Direction", Vector3(0, 0, 1));
                    var exponent = EvaluateInput(node, "Exponent", Scalar(5));
                    var baseValue = EvaluateInput(node, "Base", Scalar(0));
                    var normalLength = Math.Sqrt(
                        normal.X * normal.X + normal.Y * normal.Y + normal.Z * normal.Z);
                    var viewLength = Math.Sqrt(
                        view.X * view.X + view.Y * view.Y + view.Z * view.Z);
                    if (normalLength <= 1e-8 || viewLength <= 1e-8)
                    {
                        throw new InvalidDataException(
                            "Fresnel normal and view direction must be non-zero vectors.");
                    }

                    var dot = Math.Clamp(
                        Math.Abs(
                            (normal.X * view.X + normal.Y * view.Y + normal.Z * view.Z) /
                            (normalLength * viewLength)),
                        0,
                        1);
                    var edge = Math.Pow(1 - dot, Math.Max(0, exponent.X));
                    return Scalar(baseValue.X + (1 - baseValue.X) * edge);
                }
                case "OneMinus":
                {
                    var type = MaterialGraph.ParseValueType(node.ValueType);
                    var value = EvaluateInput(node, "A", Parse(type, node.GetInputDefault("A", ZeroFor(type))));
                    return Map(value, component => 1 - component);
                }
                case "Reroute":
                {
                    var type = MaterialGraph.ParseValueType(node.ValueType);
                    return EvaluateInput(node, "Input", Parse(type, node.GetInputDefault("Input", ZeroFor(type))));
                }
                default:
                    throw new InvalidDataException($"Node '{node.Type}' cannot produce an output.");
            }
        }

        private MaterialGraphValue ApplyBinary(
            string operation,
            MaterialGraphValue a,
            MaterialGraphValue b)
        {
            if (a.Type != b.Type)
            {
                throw new InvalidDataException("Math node inputs must have matching dimensions.");
            }

            double Apply(double left, double right) =>
                operation switch
                {
                    "Add" => left + right,
                    "Subtract" => left - right,
                    "Multiply" => left * right,
                    "Divide" when right != 0 => left / right,
                    "Divide" => throw new InvalidDataException("Divide cannot use a zero component."),
                    _ => throw new InvalidDataException($"Unknown math operation '{operation}'.")
                };

            return a.Type switch
            {
                MaterialValueType.Scalar => Scalar(Apply(a.X, b.X)),
                MaterialValueType.Vector2 => Vector2(Apply(a.X, b.X), Apply(a.Y, b.Y)),
                MaterialValueType.Vector3 => Vector3(Apply(a.X, b.X), Apply(a.Y, b.Y), Apply(a.Z, b.Z)),
                MaterialValueType.Vector4 => Vector4(
                    Apply(a.X, b.X), Apply(a.Y, b.Y), Apply(a.Z, b.Z), Apply(a.W, b.W)),
                _ => throw new InvalidDataException($"Unsupported math dimension '{a.Type}'.")
            };
        }

        private static MaterialGraphValue Map(MaterialGraphValue value, Func<double, double> map) =>
            value.Type switch
            {
                MaterialValueType.Scalar => Scalar(map(value.X)),
                MaterialValueType.Vector2 => Vector2(map(value.X), map(value.Y)),
                MaterialValueType.Vector3 => Vector3(map(value.X), map(value.Y), map(value.Z)),
                MaterialValueType.Vector4 => Vector4(map(value.X), map(value.Y), map(value.Z), map(value.W)),
                _ => throw new InvalidDataException($"Unsupported value dimension '{value.Type}'.")
            };

        private static MaterialGraphValue Combine(
            MaterialGraphValue a,
            MaterialGraphValue b,
            Func<double, double, double> combine)
        {
            if (a.Type != b.Type)
            {
                throw new InvalidDataException(
                    "Component-wise material inputs must have matching dimensions.");
            }

            return a.Type switch
            {
                MaterialValueType.Scalar => Scalar(combine(a.X, b.X)),
                MaterialValueType.Vector2 =>
                    Vector2(combine(a.X, b.X), combine(a.Y, b.Y)),
                MaterialValueType.Vector3 => Vector3(
                    combine(a.X, b.X), combine(a.Y, b.Y), combine(a.Z, b.Z)),
                MaterialValueType.Vector4 => Vector4(
                    combine(a.X, b.X), combine(a.Y, b.Y),
                    combine(a.Z, b.Z), combine(a.W, b.W)),
                _ => throw new InvalidDataException(
                    $"Unsupported value dimension '{a.Type}'.")
            };
        }

        private static MaterialGraphValue ClampComponents(
            MaterialGraphValue value,
            MaterialGraphValue minimum,
            MaterialGraphValue maximum)
        {
            static double ClampComponent(double component, double min, double max)
            {
                if (min > max)
                {
                    throw new InvalidDataException(
                        "Clamp minimum cannot exceed its maximum.");
                }

                return Math.Clamp(component, min, max);
            }

            return value.Type switch
            {
                MaterialValueType.Scalar => Scalar(
                    ClampComponent(value.X, minimum.X, maximum.X)),
                MaterialValueType.Vector2 => Vector2(
                    ClampComponent(value.X, minimum.X, maximum.X),
                    ClampComponent(value.Y, minimum.Y, maximum.Y)),
                MaterialValueType.Vector3 => Vector3(
                    ClampComponent(value.X, minimum.X, maximum.X),
                    ClampComponent(value.Y, minimum.Y, maximum.Y),
                    ClampComponent(value.Z, minimum.Z, maximum.Z)),
                MaterialValueType.Vector4 => Vector4(
                    ClampComponent(value.X, minimum.X, maximum.X),
                    ClampComponent(value.Y, minimum.Y, maximum.Y),
                    ClampComponent(value.Z, minimum.Z, maximum.Z),
                    ClampComponent(value.W, minimum.W, maximum.W)),
                _ => throw new InvalidDataException(
                    $"Unsupported value dimension '{value.Type}'.")
            };
        }

        private static MaterialGraphValue Convert(MaterialGraphValue value, MaterialValueType target) =>
            value.Type == target
                ? value
                : value.Type switch
                {
                    MaterialValueType.Scalar when target == MaterialValueType.Vector3 =>
                        Vector3(value.X, value.X, value.X),
                    MaterialValueType.Vector2 when target == MaterialValueType.Vector3 =>
                        Vector3(value.X, value.Y, 0),
                    _ => throw new InvalidDataException(
                        $"Cannot connect {MaterialGraph.Dimensions(value.Type)} to {MaterialGraph.Dimensions(target)}.")
                };

        private static string ZeroFor(MaterialValueType type) =>
            type switch
            {
                MaterialValueType.Scalar => "0",
                MaterialValueType.Vector2 => "0, 0",
                MaterialValueType.Vector3 => "0, 0, 0",
                MaterialValueType.Vector4 => "0, 0, 0, 0",
                _ => "0"
            };

        private static string OneFor(MaterialValueType type) =>
            type switch
            {
                MaterialValueType.Scalar => "1",
                MaterialValueType.Vector2 => "1, 1",
                MaterialValueType.Vector3 => "1, 1, 1",
                MaterialValueType.Vector4 => "1, 1, 1, 1",
                _ => "1"
            };
    }

    private static double ValueNoise(double x, double y, double z)
    {
        var x0 = Math.Floor(x);
        var y0 = Math.Floor(y);
        var z0 = Math.Floor(z);
        var tx = Fade(x - x0);
        var ty = Fade(y - y0);
        var tz = Fade(z - z0);

        var c000 = Hash(x0, y0, z0);
        var c100 = Hash(x0 + 1, y0, z0);
        var c010 = Hash(x0, y0 + 1, z0);
        var c110 = Hash(x0 + 1, y0 + 1, z0);
        var c001 = Hash(x0, y0, z0 + 1);
        var c101 = Hash(x0 + 1, y0, z0 + 1);
        var c011 = Hash(x0, y0 + 1, z0 + 1);
        var c111 = Hash(x0 + 1, y0 + 1, z0 + 1);

        var lower = Lerp(
            Lerp(c000, c100, tx),
            Lerp(c010, c110, tx),
            ty);
        var upper = Lerp(
            Lerp(c001, c101, tx),
            Lerp(c011, c111, tx),
            ty);
        return Lerp(lower, upper, tz);
    }

    private static double Hash(double x, double y, double z)
    {
        var value = Math.Sin(x * 127.1 + y * 311.7 + z * 74.7) * 43758.5453123;
        return value - Math.Floor(value);
    }

    private static double Fade(double value) => value * value * (3 - 2 * value);
    private static double Lerp(double a, double b, double amount) => a + (b - a) * amount;
}
