// SPDX-License-Identifier: GPL-3.0-only
namespace PearMusic;

internal static class ImpulseLibrary
{
    internal static readonly string Root = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "pear-music", "impulses");

    private static bool Valid(string file) =>
        file.Length is > 4 and <= 180 && !file.StartsWith('.') && Path.GetFileName(file) == file &&
        file.EndsWith(".wav", StringComparison.OrdinalIgnoreCase) && !file.Any(char.IsControl);

    internal static string Resolve(string file)
    {
        if (!Valid(file)) throw new InvalidDataException();
        string path = Path.Combine(Root, file);
        if (new FileInfo(path).LinkTarget != null) throw new InvalidDataException();
        return path;
    }

    public static string[] List()
    {
        try
        {
            return Directory.EnumerateFiles(Root).Select(path => Path.GetFileName(path))
                .Where(Valid).Order(StringComparer.OrdinalIgnoreCase).ToArray();
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException) { return []; }
    }

    public static async Task Import(string name, Stream source)
    {
        var target = Resolve(name);
        if (OperatingSystem.IsLinux()) Directory.CreateDirectory(Root, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
        string temp = Path.Combine(Root, "." + Guid.NewGuid().ToString("N"));
        try
        {
            await using (var output = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                if (OperatingSystem.IsLinux()) File.SetUnixFileMode(temp, UnixFileMode.UserRead | UnixFileMode.UserWrite);
                byte[] buffer = new byte[65536];
                int count;
                while ((count = await source.ReadAsync(buffer)) > 0)
                {
                    if (output.Position + count > 7 * 1024 * 1024) throw new InvalidDataException();
                    await output.WriteAsync(buffer.AsMemory(0, count));
                }
            }
            await Task.Run(() => ImpulseResponse.Read(temp));
            File.Move(temp, target, false);
        }
        finally { File.Delete(temp); }
    }
}
