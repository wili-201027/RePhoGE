using System.IO;
using RePhoGE.Editor.Models;

namespace RePhoGE.Editor.Services;

public sealed class WorldFileService
{
    private const string WorldHeader = "RePhoGE-World 1";

    public WorldDocument Load(string path)
    {
        using var reader = new StreamReader(path);
        var header = reader.ReadLine();
        if (header != WorldHeader)
        {
            throw new InvalidDataException($"Unsupported world format in '{path}'.");
        }

        var sections = new List<WorldSection>();
        var sourceLines = new List<string> { header };
        WorldSection? current = null;
        string? line;
        var lineNumber = 1;
        while ((line = reader.ReadLine()) is not null)
        {
            lineNumber++;
            sourceLines.Add(line);
            var trimmed = line.TrimEnd('\r');
            if (string.IsNullOrWhiteSpace(trimmed) || trimmed.StartsWith('#'))
            {
                continue;
            }

            if (trimmed.StartsWith('[') && trimmed.EndsWith(']'))
            {
                var name = trimmed[1..^1];
                if (string.IsNullOrWhiteSpace(name))
                {
                    throw InvalidLine(path, lineNumber, "empty section name");
                }

                current = new WorldSection(name);
                sections.Add(current);
                continue;
            }

            var separator = trimmed.IndexOf('=');
            if (current is null || separator <= 0)
            {
                throw InvalidLine(path, lineNumber, "expected a section or key=value property");
            }

            var propertyName = trimmed[..separator].Trim();
            if (propertyName.Length == 0 || current.Properties.Any(property => property.Name == propertyName))
            {
                throw InvalidLine(path, lineNumber, $"invalid or duplicate property '{propertyName}'");
            }

            current.Properties.Add(new WorldProperty(
                propertyName,
                trimmed[(separator + 1)..],
                sourceLines.Count - 1));
        }

        var world = sections.FirstOrDefault(section => section.Name == "World")
            ?? throw new InvalidDataException($"World section is missing in '{path}'.");
        if (sections.Count(section => section.Name == "World") != 1)
        {
            throw new InvalidDataException($"World section must appear once in '{path}'.");
        }

        var objectSections = sections.Where(section => section.Name != "World").ToList();
        var names = new HashSet<string>(StringComparer.Ordinal);
        foreach (var section in objectSections)
        {
            var objectName = section.Properties.FirstOrDefault(property => property.Name == "name")?.Value;
            if (string.IsNullOrWhiteSpace(objectName) || !names.Add(objectName))
            {
                throw new InvalidDataException(
                    $"Objects in '{path}' must have non-empty, unique name properties.");
            }
        }

        if (world.Properties.All(property => property.Name != "name"))
        {
            throw new InvalidDataException($"World name is missing in '{path}'.");
        }

        return new WorldDocument(path, sections, sourceLines);
    }

    public string Serialize(WorldDocument document)
    {
        var lines = document.SourceLines.ToArray();
        foreach (var section in document.Sections)
        {
            foreach (var property in section.Properties)
            {
                lines[property.SourceLine] = $"{property.Name}={property.Value}";
            }
        }

        return string.Join(Environment.NewLine, lines) + Environment.NewLine;
    }

    public static SceneNode CreateSceneTree(WorldDocument document)
    {
        var worldSection = document.Sections.Single(section => section.Name == "World");
        var worldName = worldSection.Properties.Single(property => property.Name == "name").Value;
        var root = new SceneNode(worldName, "WORLD", "◈", "#9B7BFF", worldSection.Properties);

        foreach (var section in document.Sections.Where(section => section.Name != "World"))
        {
            var name = section.Properties.Single(property => property.Name == "name").Value;
            var (glyph, color) = PresentationFor(section.Name);
            root.Children.Add(new SceneNode(name, section.Name, glyph, color, section.Properties));
        }

        return root;
    }

    private static (string Glyph, string Color) PresentationFor(string className) => className switch
    {
        "SunLight" => ("☼", "#F1B95D"),
        "PointLight" => ("●", "#59D7E8"),
        "SpotLight" => ("◉", "#F07878"),
        "SkyDomeLight" or "CubemapSkyLight" => ("◉", "#59D7E8"),
        "FogVolume" => ("▤", "#9B7BFF"),
        _ => ("◇", "#A5A8B5")
    };

    private static InvalidDataException InvalidLine(string path, int line, string message) =>
        new($"Invalid world data at {path}:{line}: {message}.");
}

public sealed class WorldDocument(string path, List<WorldSection> sections, List<string> sourceLines)
{
    public string Path { get; } = path;
    public List<WorldSection> Sections { get; } = sections;
    public List<string> SourceLines { get; } = sourceLines;
}

public sealed class WorldSection(string name)
{
    public string Name { get; } = name;
    public List<WorldProperty> Properties { get; } = [];
}
