using System.IO;

namespace RePhoGE.Editor.Services;

public sealed class ProjectFileService
{
    public const string ManifestSuffix = ".proj.rephoge";

    private const string ProjectHeader = "RePhoGE-Project 1";
    private static readonly string[] RequiredDirectories =
        ["Content", "Config", "Bins", "Saved", "Temp"];

    public ProjectDescriptor Load(string manifestPath)
    {
        var fullManifestPath = Path.GetFullPath(manifestPath);
        var fileName = Path.GetFileName(fullManifestPath);
        if (!fileName.EndsWith(ManifestSuffix, StringComparison.OrdinalIgnoreCase))
        {
            throw InvalidProject($"the project file must end with '{ManifestSuffix}'");
        }

        if (!File.Exists(fullManifestPath))
        {
            throw InvalidProject($"project file '{fullManifestPath}' does not exist");
        }

        var projectName = fileName[..^ManifestSuffix.Length];
        if (string.IsNullOrWhiteSpace(projectName))
        {
            throw InvalidProject("the project file must have a name before '.proj.rephoge'");
        }

        var lines = File.ReadAllLines(fullManifestPath);
        if (lines.Length == 0 || !lines[0].Trim().Equals(ProjectHeader, StringComparison.Ordinal))
        {
            throw InvalidProject($"'{fileName}' must start with '{ProjectHeader}'");
        }

        var properties = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        for (var index = 1; index < lines.Length; index++)
        {
            var line = lines[index].Trim();
            if (line.Length == 0 || line.StartsWith('#'))
            {
                continue;
            }

            var separator = line.IndexOf('=');
            if (separator <= 0)
            {
                throw InvalidProject($"invalid property on line {index + 1}; expected key=value");
            }

            var key = line[..separator].Trim();
            var value = line[(separator + 1)..].Trim();
            if (key.Length == 0 || !properties.TryAdd(key, value))
            {
                throw InvalidProject($"empty or duplicate property on line {index + 1}");
            }
        }

        if (!properties.TryGetValue("name", out var declaredName) ||
            !declaredName.Equals(projectName, StringComparison.OrdinalIgnoreCase))
        {
            throw InvalidProject(
                $"the 'name' property must match the manifest filename '{projectName}'");
        }

        var projectRoot = Path.GetDirectoryName(fullManifestPath)!;
        var directories = Directory.EnumerateDirectories(projectRoot)
            .ToDictionary(
                path => Path.GetFileName(path)!,
                path => path,
                StringComparer.OrdinalIgnoreCase);
        var missingDirectories = RequiredDirectories
            .Where(name => !directories.ContainsKey(name))
            .ToArray();
        if (missingDirectories.Length > 0)
        {
            throw InvalidProject(
                $"missing required folders beside the manifest: {string.Join(", ", missingDirectories)}");
        }

        return new ProjectDescriptor(
            projectName,
            projectRoot,
            fullManifestPath,
            directories["Content"]);
    }

    public static string? FindDefaultDemoProject()
    {
        var startingPoints = new[] { AppContext.BaseDirectory, Environment.CurrentDirectory };
        foreach (var startingPoint in startingPoints)
        {
            var directory = new DirectoryInfo(startingPoint);
            while (directory is not null)
            {
                var candidate = Path.Combine(directory.FullName, "Project", "RePhoGE.proj.rephoge");
                if (File.Exists(candidate))
                {
                    return candidate;
                }

                directory = directory.Parent;
            }
        }

        return null;
    }

    private static InvalidDataException InvalidProject(string reason) =>
        new($"Invalid RePhoGE project: {reason}.");
}

public sealed record ProjectDescriptor(
    string Name,
    string RootPath,
    string ManifestPath,
    string ContentPath);
