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

        if ((File.GetAttributes(directories["Content"]) & FileAttributes.ReparsePoint) != 0)
        {
            throw InvalidProject("the Content folder cannot be a symbolic link or junction");
        }

        return new ProjectDescriptor(
            projectName,
            projectRoot,
            fullManifestPath,
            directories["Content"]);
    }

    public ProjectDescriptor CreateProject(string parentDirectory, string projectName)
    {
        var normalizedName = projectName.Trim();
        ValidateProjectName(normalizedName);

        var fullParent = Path.GetFullPath(parentDirectory);
        if (!Directory.Exists(fullParent))
        {
            throw InvalidProject($"the selected parent folder '{fullParent}' does not exist");
        }

        fullParent = ResolveExistingPath(fullParent);
        ValidateCreationLocation(fullParent);
        var projectRoot = Path.GetFullPath(Path.Combine(fullParent, normalizedName));
        if (Directory.Exists(projectRoot) || File.Exists(projectRoot))
        {
            throw InvalidProject($"'{projectRoot}' already exists; choose a new project name");
        }

        var stagingRoot = Path.Combine(
            fullParent,
            $".{normalizedName}.rephoge-{Guid.NewGuid():N}.tmp");
        Directory.CreateDirectory(stagingRoot);
        try
        {
            foreach (var directory in RequiredDirectories)
            {
                Directory.CreateDirectory(Path.Combine(stagingRoot, directory));
            }

            var stagingManifest = Path.Combine(stagingRoot, normalizedName + ManifestSuffix);
            using (var stream = new FileStream(stagingManifest, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            using (var writer = new StreamWriter(stream))
            {
                writer.WriteLine(ProjectHeader);
                writer.WriteLine($"name={normalizedName}");
            }

            Directory.Move(stagingRoot, projectRoot);
        }
        catch (Exception creationException) when (
            creationException is IOException or UnauthorizedAccessException or ArgumentException)
        {
            if (Directory.Exists(stagingRoot))
            {
                try
                {
                    Directory.Delete(stagingRoot, recursive: true);
                }
                catch (Exception cleanupException) when (
                    cleanupException is IOException or UnauthorizedAccessException)
                {
                    throw new IOException(
                        "Project creation failed, and its temporary staging folder could not be removed.",
                        new AggregateException(creationException, cleanupException));
                }
            }

            throw;
        }

        var manifestPath = Path.Combine(projectRoot, normalizedName + ManifestSuffix);
        return Load(manifestPath);
    }

    private static void ValidateProjectName(string projectName)
    {
        var deviceName = projectName.Split('.')[0];
        var reservedDeviceNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
        {
            "CON", "PRN", "AUX", "NUL",
            "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
            "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"
        };
        if (string.IsNullOrWhiteSpace(projectName) ||
            projectName is "." or ".." ||
            projectName.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 ||
            projectName.Contains(Path.DirectorySeparatorChar) ||
            projectName.Contains(Path.AltDirectorySeparatorChar) ||
            projectName.EndsWith(' ') ||
            projectName.EndsWith('.') ||
            reservedDeviceNames.Contains(deviceName))
        {
            throw InvalidProject("the project name is not a valid Windows folder name");
        }
    }

    private static void ValidateCreationLocation(string parentDirectory)
    {
        if (string.Equals(
                TrimEndingSeparator(parentDirectory),
                TrimEndingSeparator(Path.GetPathRoot(parentDirectory)!),
                StringComparison.OrdinalIgnoreCase))
        {
            throw InvalidProject("choose a project folder below a drive root");
        }

        var current = new DirectoryInfo(parentDirectory);
        for (var directory = current; directory is not null; directory = directory.Parent)
        {
            if (Directory.EnumerateFiles(directory.FullName, "*" + ManifestSuffix, SearchOption.TopDirectoryOnly).Any())
            {
                throw InvalidProject("new projects cannot be created inside an existing RePhoGE project");
            }

            if (Directory.Exists(Path.Combine(directory.FullName, ".git")) ||
                File.Exists(Path.Combine(directory.FullName, ".git")))
            {
                throw InvalidProject("new projects cannot be created inside a Git working tree");
            }
        }

        var protectedDirectories = new[]
        {
            Environment.GetFolderPath(Environment.SpecialFolder.Windows),
            Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),
            Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86),
            Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData),
            Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData)
        };

        foreach (var protectedDirectory in protectedDirectories.Where(path => !string.IsNullOrWhiteSpace(path)))
        {
            if (IsSameOrChildPath(parentDirectory, Path.GetFullPath(protectedDirectory)))
            {
                throw InvalidProject($"new projects cannot be created inside the protected system folder '{protectedDirectory}'");
            }
        }

        var userProfile = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        if (!string.IsNullOrWhiteSpace(userProfile) &&
            string.Equals(
                TrimEndingSeparator(parentDirectory),
                TrimEndingSeparator(Path.GetFullPath(userProfile)),
                StringComparison.OrdinalIgnoreCase))
        {
            throw InvalidProject("choose a folder below your user profile rather than the profile root itself");
        }
    }

    private static string ResolveExistingPath(string path)
    {
        var fullPath = Path.GetFullPath(path);
        var current = Path.GetPathRoot(fullPath)!;
        var remaining = fullPath[current.Length..]
            .Split(Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries);

        foreach (var segment in remaining)
        {
            current = Path.Combine(current, segment);
            if (!Directory.Exists(current))
            {
                continue;
            }

            var directory = new DirectoryInfo(current);
            if ((directory.Attributes & FileAttributes.ReparsePoint) != 0)
            {
                current = directory.ResolveLinkTarget(returnFinalTarget: true)?.FullName ?? current;
            }
        }

        return Path.GetFullPath(current);
    }

    private static bool IsSameOrChildPath(string candidate, string parent)
    {
        var relative = Path.GetRelativePath(TrimEndingSeparator(parent), TrimEndingSeparator(candidate));
        return relative == "." ||
            (!Path.IsPathRooted(relative) &&
             relative != ".." &&
             !relative.StartsWith(".." + Path.DirectorySeparatorChar, StringComparison.Ordinal));
    }

    private static string TrimEndingSeparator(string path) =>
        Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));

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
