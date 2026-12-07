using System.IO;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace RePhoGE.Editor.Services;

public enum TypedAssetKind
{
    Character,
    Enum,
    Struct,
    Vfx,
    Widget
}

public sealed record TypedAssetDocument(string Path, TypedAssetKind Kind, string JsonText)
{
    public string Name => System.IO.Path.GetFileNameWithoutExtension(Path);
}

public sealed class TypedAssetFileService
{
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        PropertyNameCaseInsensitive = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        WriteIndented = true
    };

    private static readonly HashSet<string> BaseClasses = new(StringComparer.Ordinal)
    {
        "Actor", "Pawn", "Character", "Controller", "AIController"
    };

    private static readonly Dictionary<string, string?> ParentClasses = new(StringComparer.Ordinal)
    {
        ["Actor"] = null,
        ["Pawn"] = "Actor",
        ["Character"] = "Pawn",
        ["Controller"] = "Actor",
        ["AIController"] = "Controller"
    };

    private static readonly HashSet<string> WidgetTypes = new(StringComparer.Ordinal)
    {
        "Canvas", "Panel", "Text", "Button", "Image"
    };

    private static readonly HashSet<string> EnumUnderlyingTypes = new(StringComparer.Ordinal)
    {
        "byte", "sbyte", "short", "ushort", "int", "uint", "long", "ulong"
    };

    public TypedAssetDocument Load(string path)
    {
        var kind = KindForPath(path);
        var json = File.ReadAllText(path);
        return new TypedAssetDocument(path, kind, Validate(kind, json));
    }

    public void Save(TypedAssetDocument document, string jsonText)
    {
        var normalized = Validate(document.Kind, jsonText);
        File.WriteAllText(document.Path, normalized);
    }

    public void ValidateJson(TypedAssetKind kind, string json) => _ = Validate(kind, json);

    public static TypedAssetKind KindForPath(string path) =>
        System.IO.Path.GetExtension(path).ToLowerInvariant() switch
        {
            ".character" => TypedAssetKind.Character,
            ".enum" => TypedAssetKind.Enum,
            ".struct" => TypedAssetKind.Struct,
            ".vfx" => TypedAssetKind.Vfx,
            ".widget" => TypedAssetKind.Widget,
            _ => throw new InvalidDataException($"No typed editor supports '{System.IO.Path.GetExtension(path)}'.")
        };

    private static string Validate(TypedAssetKind kind, string json)
    {
        try
        {
            var normalized = kind switch
            {
                TypedAssetKind.Character => Normalize(Deserialize<CharacterBlueprintData>(json), ValidateCharacter),
                TypedAssetKind.Enum => Normalize(Deserialize<EnumAssetData>(json), ValidateEnum),
                TypedAssetKind.Struct => Normalize(Deserialize<StructAssetData>(json), ValidateStruct),
                TypedAssetKind.Vfx => Normalize(Deserialize<VfxAssetData>(json), ValidateVfx),
                TypedAssetKind.Widget => Normalize(Deserialize<WidgetAssetData>(json), ValidateWidget),
                _ => throw new InvalidDataException($"Unsupported asset type '{kind}'.")
            };
            return normalized;
        }
        catch (JsonException exception)
        {
            throw new InvalidDataException($"Invalid {kind} JSON: {exception.Message}", exception);
        }
    }

    private static T Deserialize<T>(string json) where T : class =>
        JsonSerializer.Deserialize<T>(json, JsonOptions)
        ?? throw new InvalidDataException("The asset JSON must contain an object.");

    private static string Normalize<T>(T data, Action<T> validate)
    {
        validate(data);
        return JsonSerializer.Serialize(data, JsonOptions);
    }

    private static void ValidateHeader(int version, string name, string kind)
    {
        if (version != 1 || string.IsNullOrWhiteSpace(name))
        {
            throw new InvalidDataException($"{kind} assets require version 1 and a non-empty name.");
        }
    }

    private static void ValidateEnum(EnumAssetData data)
    {
        ValidateHeader(data.Version, data.Name, "Enum");
        var values = RequireItems(data.Values, "Enum values");
        if (data.UnderlyingType is null || !EnumUnderlyingTypes.Contains(data.UnderlyingType))
        {
            throw new InvalidDataException($"'{data.UnderlyingType}' is not a supported enum underlying type.");
        }

        EnsureUniqueNames(values.Select(value => value.Name), "enum value");
        if (values.Any(value => !FitsUnderlyingType(value.Value, data.UnderlyingType)))
        {
            throw new InvalidDataException(
                $"Enum values must fit the '{data.UnderlyingType}' underlying type.");
        }
    }

    private static void ValidateStruct(StructAssetData data)
    {
        ValidateHeader(data.Version, data.Name, "Struct");
        var fields = RequireItems(data.Fields, "Struct fields");
        EnsureUniqueNames(fields.Select(field => field.Name), "struct field");
        if (fields.Any(field =>
                string.IsNullOrWhiteSpace(field.Type) ||
                !Regex.IsMatch(field.Type, @"^[A-Za-z_][A-Za-z0-9_.]*$")))
        {
            throw new InvalidDataException("Struct field types must be valid type names.");
        }
    }

    private static void ValidateVfx(VfxAssetData data)
    {
        ValidateHeader(data.Version, data.Name, "VFX");
        var emitters = RequireItems(data.Emitters, "VFX emitters");
        EnsureUniqueNames(emitters.Select(emitter => emitter.Name), "emitter");
        if (emitters.Any(emitter =>
                !double.IsFinite(emitter.Rate) || emitter.Rate < 0 ||
                !double.IsFinite(emitter.Lifetime) || emitter.Lifetime <= 0 ||
                string.IsNullOrWhiteSpace(emitter.Color) || !IsColor(emitter.Color)))
        {
            throw new InvalidDataException("VFX emitters require a non-negative rate, positive lifetime, and #RRGGBB color.");
        }
    }

    private static void ValidateWidget(WidgetAssetData data)
    {
        ValidateHeader(data.Version, data.Name, "Widget");
        ValidateWidgetNode(data.Root, new HashSet<string>(StringComparer.Ordinal));
    }

    private static void ValidateWidgetNode(WidgetNodeData? node, HashSet<string> names)
    {
        if (node is null ||
            node.Type is null ||
            node.Name is null ||
            !WidgetTypes.Contains(node.Type) ||
            string.IsNullOrWhiteSpace(node.Name) ||
            !names.Add(node.Name))
        {
            throw new InvalidDataException("Widget nodes must have unique names and a supported type.");
        }

        if (node.Type is "Text" or "Button" && string.IsNullOrWhiteSpace(node.Text))
        {
            throw new InvalidDataException($"Widget node '{node.Name}' requires text.");
        }

        foreach (var child in RequireItems(node.Children, $"Children of '{node.Name}'"))
        {
            ValidateWidgetNode(child, names);
        }
    }

    private static void ValidateCharacter(CharacterBlueprintData data)
    {
        ValidateHeader(data.Version, data.Name, "Character blueprint");
        if (!BaseClasses.Contains(data.ParentClass))
        {
            throw new InvalidDataException(
                $"Character blueprint parent must be one of {string.Join(", ", BaseClasses)}.");
        }

        if (!string.IsNullOrWhiteSpace(data.ControllerClass) && !BaseClasses.Contains(data.ControllerClass))
        {
            throw new InvalidDataException($"Unknown controller class '{data.ControllerClass}'.");
        }

        var componentList = RequireItems(data.Components, "Character components");
        var logic = RequireItems(data.Logic, "Character logic");
        var scripts = RequireItems(data.Scripts, "Character scripts");
        EnsureUniqueNames(componentList.Select(component => component.Id), "component id");
        EnsureUniqueNames(componentList.Select(component => component.Name), "component");
        var components = componentList.ToDictionary(component => component.Id, StringComparer.Ordinal);
        foreach (var component in componentList)
        {
            if (string.IsNullOrWhiteSpace(component.Type) ||
                (component.ParentId is not null && !components.ContainsKey(component.ParentId)))
            {
                throw new InvalidDataException($"Component '{component.Name}' has an invalid type or parent.");
            }

            var visited = new HashSet<string>(StringComparer.Ordinal) { component.Id };
            var parentId = component.ParentId;
            while (parentId is not null)
            {
                if (!visited.Add(parentId))
                {
                    throw new InvalidDataException("Character component attachment contains a cycle.");
                }

                parentId = components[parentId].ParentId;
            }
        }

        if (logic.Any(node =>
                string.IsNullOrWhiteSpace(node.Event) ||
                string.IsNullOrWhiteSpace(node.Action)))
        {
            throw new InvalidDataException("Character logic entries require an event and an action.");
        }

        if (scripts.Any(string.IsNullOrWhiteSpace))
        {
            throw new InvalidDataException("Script references cannot be empty.");
        }
    }

    private static IReadOnlyList<T> RequireItems<T>(List<T>? items, string description) where T : class
    {
        if (items is null || items.Any(item => item is null))
        {
            throw new InvalidDataException($"{description} must be an array without null entries.");
        }

        return items;
    }

    private static void EnsureUniqueNames(IEnumerable<string> names, string itemName)
    {
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var name in names)
        {
            if (string.IsNullOrWhiteSpace(name) || !seen.Add(name))
            {
                throw new InvalidDataException($"Every {itemName} must have a unique, non-empty name.");
            }
        }
    }

    private static bool IsColor(string color) =>
        color.Length == 7 &&
        color[0] == '#' &&
        color.Skip(1).All(Uri.IsHexDigit);

    private static bool FitsUnderlyingType(long value, string type) => type switch
    {
        "byte" => value is >= byte.MinValue and <= byte.MaxValue,
        "sbyte" => value is >= sbyte.MinValue and <= sbyte.MaxValue,
        "short" => value is >= short.MinValue and <= short.MaxValue,
        "ushort" => value is >= ushort.MinValue and <= ushort.MaxValue,
        "int" => value is >= int.MinValue and <= int.MaxValue,
        "uint" => value is >= uint.MinValue and <= uint.MaxValue,
        "long" => true,
        "ulong" => value >= 0,
        _ => false
    };

    public static IReadOnlyDictionary<string, string?> BuiltInParentClasses => ParentClasses;
}

public sealed class EnumAssetData
{
    public int Version { get; set; } = 1;
    public string Name { get; set; } = "NewEnum";
    public string UnderlyingType { get; set; } = "int";
    public List<EnumValueData> Values { get; set; } = [];
}

public sealed class EnumValueData
{
    public string Name { get; set; } = string.Empty;
    public long Value { get; set; }
}

public sealed class StructAssetData
{
    public int Version { get; set; } = 1;
    public string Name { get; set; } = "NewStruct";
    public List<StructFieldData> Fields { get; set; } = [];
}

public sealed class StructFieldData
{
    public string Name { get; set; } = string.Empty;
    public string Type { get; set; } = "float";
    public string DefaultValue { get; set; } = "0";
}

public sealed class VfxAssetData
{
    public int Version { get; set; } = 1;
    public string Name { get; set; } = "NewEffect";
    public List<VfxEmitterData> Emitters { get; set; } = [];
}

public sealed class VfxEmitterData
{
    public string Name { get; set; } = "Emitter";
    public double Rate { get; set; } = 20;
    public double Lifetime { get; set; } = 1;
    public string Color { get; set; } = "#5ED6A1";
}

public sealed class WidgetAssetData
{
    public int Version { get; set; } = 1;
    public string Name { get; set; } = "NewWidget";
    public WidgetNodeData Root { get; set; } = new();
}

public sealed class WidgetNodeData
{
    public string Type { get; set; } = "Canvas";
    public string Name { get; set; } = "Root";
    public string Text { get; set; } = string.Empty;
    public List<WidgetNodeData> Children { get; set; } = [];
}

public sealed class CharacterBlueprintData
{
    public int Version { get; set; } = 1;
    public string Name { get; set; } = "NewCharacter";
    public string ParentClass { get; set; } = "Character";
    public string ControllerClass { get; set; } = "AIController";
    public List<CharacterComponentData> Components { get; set; } = [];
    public List<CharacterLogicData> Logic { get; set; } = [];
    public List<string> Scripts { get; set; } = [];
}

public sealed class CharacterComponentData
{
    public string Id { get; set; } = string.Empty;
    public string Name { get; set; } = string.Empty;
    public string Type { get; set; } = "SceneComponent";
    public string? ParentId { get; set; }
    public string Asset { get; set; } = string.Empty;
}

public sealed class CharacterLogicData
{
    public string Event { get; set; } = "BeginPlay";
    public string Action { get; set; } = "Print";
    public string Target { get; set; } = string.Empty;
}
