using System.Buffers.Binary;
using System.Globalization;
using System.IO;
using System.Windows.Media.Media3D;

namespace RePhoGE.Editor.Controls;

internal static class MaterialPreviewMeshFactory
{
    private const int MaximumStlTriangles = 250_000;
    private const long MaximumStlBytes = 100 * 1024 * 1024;
    private const int PrimitiveSegments = 32;

    public static MeshGeometry3D CreatePrimitive(string shape) =>
        shape switch
        {
            "Sphere" => CreateSphere(),
            "Cube" => CreateCube(),
            "Cylinder" => CreateCylinder(),
            "Cone" => CreateCone(),
            _ => throw new InvalidDataException($"Unsupported preview shape '{shape}'.")
        };

    public static MeshGeometry3D LoadStl(string path)
    {
        var fileInfo = new FileInfo(path);
        if (!fileInfo.Exists)
        {
            throw new FileNotFoundException("The selected STL preview mesh does not exist.", path);
        }

        if (fileInfo.Length > MaximumStlBytes)
        {
            throw new InvalidDataException("STL preview meshes must be 100 MB or smaller.");
        }

        var data = File.ReadAllBytes(path);
        var rawTriangles = IsBinaryStl(data)
            ? ReadBinaryStl(data)
            : ReadAsciiStl(data);

        if (rawTriangles.Count == 0)
        {
            throw new InvalidDataException("The selected STL file contains no triangles.");
        }

        var minimum = new Point3D(
            rawTriangles.SelectMany(triangle => triangle).Min(point => point.X),
            rawTriangles.SelectMany(triangle => triangle).Min(point => point.Y),
            rawTriangles.SelectMany(triangle => triangle).Min(point => point.Z));
        var maximum = new Point3D(
            rawTriangles.SelectMany(triangle => triangle).Max(point => point.X),
            rawTriangles.SelectMany(triangle => triangle).Max(point => point.Y),
            rawTriangles.SelectMany(triangle => triangle).Max(point => point.Z));
        var center = new Point3D(
            (minimum.X + maximum.X) * 0.5,
            (minimum.Y + maximum.Y) * 0.5,
            (minimum.Z + maximum.Z) * 0.5);
        var largestExtent = Math.Max(
            maximum.X - minimum.X,
            Math.Max(maximum.Y - minimum.Y, maximum.Z - minimum.Z));
        if (largestExtent <= 0 || !double.IsFinite(largestExtent))
        {
            throw new InvalidDataException("The selected STL file has invalid or zero-sized geometry.");
        }

        var scale = 1.8 / largestExtent;
        var mesh = new MeshGeometry3D();
        foreach (var triangle in rawTriangles)
        {
            AddTriangle(
                mesh,
                Normalize(triangle[0], center, scale),
                Normalize(triangle[1], center, scale),
                Normalize(triangle[2], center, scale));
        }

        return mesh;
    }

    private static MeshGeometry3D CreateSphere()
    {
        var mesh = new MeshGeometry3D();
        const int rings = 20;
        for (var ring = 0; ring <= rings; ring++)
        {
            var latitude = Math.PI * ring / rings;
            var y = Math.Cos(latitude);
            var radius = Math.Sin(latitude);
            for (var segment = 0; segment <= PrimitiveSegments; segment++)
            {
                var longitude = 2 * Math.PI * segment / PrimitiveSegments;
                var normal = new Vector3D(
                    radius * Math.Cos(longitude),
                    y,
                    radius * Math.Sin(longitude));
                mesh.Positions.Add(new Point3D(normal.X, normal.Y, normal.Z));
                mesh.Normals.Add(normal);
            }
        }

        for (var ring = 0; ring < rings; ring++)
        {
            for (var segment = 0; segment < PrimitiveSegments; segment++)
            {
                var first = ring * (PrimitiveSegments + 1) + segment;
                var nextRing = first + PrimitiveSegments + 1;
                AddQuad(mesh, first, first + 1, nextRing + 1, nextRing);
            }
        }

        return mesh;
    }

    private static MeshGeometry3D CreateCube()
    {
        var mesh = new MeshGeometry3D();
        AddFace(mesh, new Point3D(-1, -1, 1), new Point3D(1, -1, 1),
            new Point3D(1, 1, 1), new Point3D(-1, 1, 1), new Vector3D(0, 0, 1));
        AddFace(mesh, new Point3D(1, -1, -1), new Point3D(-1, -1, -1),
            new Point3D(-1, 1, -1), new Point3D(1, 1, -1), new Vector3D(0, 0, -1));
        AddFace(mesh, new Point3D(-1, -1, -1), new Point3D(-1, -1, 1),
            new Point3D(-1, 1, 1), new Point3D(-1, 1, -1), new Vector3D(-1, 0, 0));
        AddFace(mesh, new Point3D(1, -1, 1), new Point3D(1, -1, -1),
            new Point3D(1, 1, -1), new Point3D(1, 1, 1), new Vector3D(1, 0, 0));
        AddFace(mesh, new Point3D(-1, 1, 1), new Point3D(1, 1, 1),
            new Point3D(1, 1, -1), new Point3D(-1, 1, -1), new Vector3D(0, 1, 0));
        AddFace(mesh, new Point3D(-1, -1, -1), new Point3D(1, -1, -1),
            new Point3D(1, -1, 1), new Point3D(-1, -1, 1), new Vector3D(0, -1, 0));
        return mesh;
    }

    private static MeshGeometry3D CreateCylinder()
    {
        var mesh = new MeshGeometry3D();
        for (var segment = 0; segment < PrimitiveSegments; segment++)
        {
            var angle0 = 2 * Math.PI * segment / PrimitiveSegments;
            var angle1 = 2 * Math.PI * (segment + 1) / PrimitiveSegments;
            var bottom0 = new Point3D(0.75 * Math.Cos(angle0), -0.8, 0.75 * Math.Sin(angle0));
            var bottom1 = new Point3D(0.75 * Math.Cos(angle1), -0.8, 0.75 * Math.Sin(angle1));
            var top0 = new Point3D(bottom0.X, 0.8, bottom0.Z);
            var top1 = new Point3D(bottom1.X, 0.8, bottom1.Z);
            AddTriangle(mesh, bottom0, top0, top1);
            AddTriangle(mesh, bottom0, top1, bottom1);
            AddTriangle(mesh, new Point3D(0, -0.8, 0), bottom0, bottom1);
            AddTriangle(mesh, new Point3D(0, 0.8, 0), top1, top0);
        }

        return mesh;
    }

    private static MeshGeometry3D CreateCone()
    {
        var mesh = new MeshGeometry3D();
        var apex = new Point3D(0, 0.9, 0);
        for (var segment = 0; segment < PrimitiveSegments; segment++)
        {
            var angle0 = 2 * Math.PI * segment / PrimitiveSegments;
            var angle1 = 2 * Math.PI * (segment + 1) / PrimitiveSegments;
            var base0 = new Point3D(0.8 * Math.Cos(angle0), -0.8, 0.8 * Math.Sin(angle0));
            var base1 = new Point3D(0.8 * Math.Cos(angle1), -0.8, 0.8 * Math.Sin(angle1));
            AddTriangle(mesh, base0, apex, base1);
            AddTriangle(mesh, new Point3D(0, -0.8, 0), base0, base1);
        }

        return mesh;
    }

    private static void AddFace(
        MeshGeometry3D mesh,
        Point3D bottomLeft,
        Point3D bottomRight,
        Point3D topRight,
        Point3D topLeft,
        Vector3D normal)
    {
        var start = mesh.Positions.Count;
        mesh.Positions.Add(bottomLeft);
        mesh.Positions.Add(bottomRight);
        mesh.Positions.Add(topRight);
        mesh.Positions.Add(topLeft);
        for (var index = 0; index < 4; index++)
        {
            mesh.Normals.Add(normal);
        }

        AddQuad(mesh, start, start + 1, start + 2, start + 3);
    }

    private static void AddQuad(MeshGeometry3D mesh, int first, int second, int third, int fourth)
    {
        mesh.TriangleIndices.Add(first);
        mesh.TriangleIndices.Add(second);
        mesh.TriangleIndices.Add(third);
        mesh.TriangleIndices.Add(first);
        mesh.TriangleIndices.Add(third);
        mesh.TriangleIndices.Add(fourth);
    }

    private static void AddTriangle(MeshGeometry3D mesh, Point3D first, Point3D second, Point3D third)
    {
        var normal = Vector3D.CrossProduct(second - first, third - first);
        if (normal.LengthSquared > 0)
        {
            normal.Normalize();
        }
        else
        {
            normal = new Vector3D(0, 1, 0);
        }

        var index = mesh.Positions.Count;
        mesh.Positions.Add(first);
        mesh.Positions.Add(second);
        mesh.Positions.Add(third);
        mesh.Normals.Add(normal);
        mesh.Normals.Add(normal);
        mesh.Normals.Add(normal);
        mesh.TriangleIndices.Add(index);
        mesh.TriangleIndices.Add(index + 1);
        mesh.TriangleIndices.Add(index + 2);
    }

    private static bool IsBinaryStl(byte[] data)
    {
        if (data.Length < 84)
        {
            return false;
        }

        var triangleCount = BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(80, 4));
        if (84L + triangleCount * 50L != data.Length)
        {
            return false;
        }

        if (triangleCount > MaximumStlTriangles)
        {
            throw new InvalidDataException("STL preview meshes cannot contain more than 250,000 triangles.");
        }

        return true;
    }

    private static List<Point3D[]> ReadBinaryStl(byte[] data)
    {
        var triangleCount = checked((int)BinaryPrimitives.ReadUInt32LittleEndian(data.AsSpan(80, 4)));
        var triangles = new List<Point3D[]>(triangleCount);
        var offset = 84;
        for (var triangle = 0; triangle < triangleCount; triangle++)
        {
            offset += 12;
            var vertices = new Point3D[3];
            for (var vertex = 0; vertex < vertices.Length; vertex++)
            {
                var x = ReadFloat(data, offset);
                var y = ReadFloat(data, offset + 4);
                var z = ReadFloat(data, offset + 8);
                if (!float.IsFinite(x) || !float.IsFinite(y) || !float.IsFinite(z))
                {
                    throw new InvalidDataException("The selected STL file contains invalid vertex coordinates.");
                }

                vertices[vertex] = new Point3D(x, y, z);
                offset += 12;
            }

            triangles.Add(vertices);
            offset += 2;
        }

        return triangles;
    }

    private static List<Point3D[]> ReadAsciiStl(byte[] data)
    {
        var triangles = new List<Point3D[]>();
        var vertices = new List<Point3D>(3);
        using var reader = new StringReader(System.Text.Encoding.ASCII.GetString(data));
        while (reader.ReadLine() is { } line)
        {
            var parts = line.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length != 4 || !parts[0].Equals("vertex", StringComparison.OrdinalIgnoreCase))
            {
                continue;
            }

            if (!double.TryParse(parts[1], NumberStyles.Float, CultureInfo.InvariantCulture, out var x) ||
                !double.TryParse(parts[2], NumberStyles.Float, CultureInfo.InvariantCulture, out var y) ||
                !double.TryParse(parts[3], NumberStyles.Float, CultureInfo.InvariantCulture, out var z) ||
                !double.IsFinite(x) || !double.IsFinite(y) || !double.IsFinite(z))
            {
                throw new InvalidDataException("The selected STL file contains invalid vertex coordinates.");
            }

            vertices.Add(new Point3D(x, y, z));
            if (vertices.Count == 3)
            {
                triangles.Add(vertices.ToArray());
                vertices.Clear();
                if (triangles.Count > MaximumStlTriangles)
                {
                    throw new InvalidDataException("STL preview meshes cannot contain more than 250,000 triangles.");
                }
            }
        }

        if (vertices.Count != 0)
        {
            throw new InvalidDataException("The selected ASCII STL file ends with an incomplete triangle.");
        }

        return triangles;
    }

    private static float ReadFloat(byte[] data, int offset) =>
        BitConverter.Int32BitsToSingle(BinaryPrimitives.ReadInt32LittleEndian(data.AsSpan(offset, 4)));

    private static Point3D Normalize(Point3D point, Point3D center, double scale) =>
        new((point.X - center.X) * scale, (point.Y - center.Y) * scale, (point.Z - center.Z) * scale);
}
