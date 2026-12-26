using System.IO.Compression;

namespace DriftDroidBuilder;

/// <summary>
/// The Pulsar mods the builder can make besides Retro Rewind. Their files are not DriftDroid's to
/// hand out, so the player brings the download they got from the mod's own page. Each becomes a game
/// of its own: a small mod pack for the Android app, or an .nro on Switch.
///
/// The same list is in runtime/include/mod_product.h; check_mods.py compares them.
/// </summary>
/// <param name="Id">The profile in projects/mkwii/recomp.yml.</param>
/// <param name="Folder">The mod's folder on the SD card, as its download has it.</param>
/// <param name="Xml">Its file in the download's riivolution folder.</param>
/// <param name="PackFolder">Where the profile looks for it, under PulsarPacks/completed.</param>
/// <param name="CodeSha256">Binaries/Code.pul of the supported release. Other releases need their own
/// profile checked and tested first, so they are refused.</param>
public sealed record Mod(string Id, string Name, string Release, string Folder, string Xml, string PackFolder,
    string Nro, string FileName, string CodeSha256)
{
    public static readonly Mod[] All =
    {
        new("item-fever", "Item Fever", "1.1.2", "ItemFever", "ItemFever.xml", "ItemFever", "ItemFever.nro", "ItemFever",
            "bfc111b508b4316a47091e5cc747962eb6ea427e944f51dba65a18e5e511b22c"),
        new("mkw-deluxe", "Mario Kart Wii Deluxe", "X.5", "mkwdx", "Deluxe.xml", "Deluxe", "MKWDeluxe.nro", "MKWDeluxe",
            "078cf9d0c27d3524577d38890bbfb423a7ab788c5968186e2614c9db0cd9c940"),
    };

    public static Mod? Find(string id) => All.FirstOrDefault(m => m.Id.Equals(id, StringComparison.OrdinalIgnoreCase));

    /// <summary>The library inside the Android mod pack.</summary>
    public string Library => $"lib{FileName}.so";
}

/// <summary>A mod's download on this computer: the .zip, or the folder it was unpacked into.</summary>
public sealed class ModSource : IDisposable
{
    private const long MaxFile = 64L << 20;

    private readonly ZipArchive? _zip;
    private readonly string _path;
    private readonly string _prefix;

    public Mod Mod { get; }

    /// <summary>Opens the download, or explains why it cannot be used.</summary>
    public ModSource(Mod mod, string path)
    {
        Mod = mod;
        _path = path;
        try
        {
            var code = $"{mod.Folder}/Binaries/Code.pul";
            if (Directory.Exists(path))
            {
                // The folder with the mod's folder in it, or that folder itself.
                var root = new[] { path, Path.GetDirectoryName(Path.TrimEndingDirectorySeparator(path)) ?? path }
                    .FirstOrDefault(p => File.Exists(Path.Combine(p, code)));
                _prefix = "";
                _path = root ?? throw NotThis(mod);
            }
            else
            {
                _zip = ZipFile.OpenRead(path);
                var entry = _zip.Entries.Select(e => e.FullName.Replace('\\', '/'))
                    .FirstOrDefault(n => n == code || n.EndsWith("/" + code, StringComparison.Ordinal));
                _prefix = entry?[..^code.Length] ?? throw NotThis(mod);
            }
            if (Files.Sha256(Read(code)) != mod.CodeSha256)
            {
                throw new BuildException(string.Format(
                    I18n.T("This is {0}, but another release of it. This builder supports {0} {1}: get that download, or look for a newer DriftDroid Builder."),
                    mod.Name, mod.Release));
            }
            _ = Read($"riivolution/{mod.Xml}");
        }
        catch (Exception e)
        {
            _zip?.Dispose();
            if (e is InvalidDataException)
            {
                throw new BuildException(I18n.T("That file is not a .zip the builder can read. Download it again."));
            }
            if (e is IOException or UnauthorizedAccessException)
            {
                throw new BuildException(e.Message);
            }
            throw;
        }
    }

    private static BuildException NotThis(Mod mod) => new(string.Format(
        I18n.T("There is no {0} in there. Choose the .zip from the mod's own page (with a folder called {1} in it)."),
        mod.Name, mod.Folder));

    private byte[] Read(string relative)
    {
        if (_zip == null)
        {
            var file = new FileInfo(Path.Combine(_path, relative));
            return file.Exists && file.Length <= MaxFile ? File.ReadAllBytes(file.FullName) : throw NotThis(Mod);
        }
        var entry = _zip.Entries.FirstOrDefault(e => e.FullName.Replace('\\', '/') == _prefix + relative);
        if (entry == null || entry.Length > MaxFile)
        {
            throw NotThis(Mod);
        }
        using var stream = entry.Open();
        using var memory = new MemoryStream();
        stream.CopyTo(memory);
        return memory.ToArray();
    }

    /// <summary>Puts what the translator reads where the mod's profile expects it.</summary>
    public void CopyTo(string repo)
    {
        var pack = Path.Combine(repo, "PulsarPacks", "completed", Mod.PackFolder);
        foreach (var relative in new[] { $"{Mod.Folder}/Binaries/Code.pul", $"riivolution/{Mod.Xml}" })
        {
            var target = Path.Combine(pack, relative);
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            File.WriteAllBytes(target, Read(relative));
        }
    }

    public void Dispose() => _zip?.Dispose();
}
