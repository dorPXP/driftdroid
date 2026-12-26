namespace DriftDroidBuilder;

/// <summary>
/// The Switch .nro files: the linked .elf plus icon, title (NACP) and a RomFS holding the files the
/// app installs on its first start, the same layout the release NROs use.
/// </summary>
public static class SwitchPackaging
{
    private static readonly (string Elf, string Nro, string Nacp)[] Products =
    {
        ("WiiCompiled.elf", "DriftDroid.nro", "app.nacp"),
        ("RetroRewind.elf", "RetroRewind.nro", "app-retrorewind.nacp"),
    };

    public static List<string> MakeNros(string toolkit, string work, string dkp, string output, bool retroRewind)
    {
        // A RetroRewind.nro left from an earlier build would not match this one.
        var stale = Path.Combine(output, "switch", "RetroRewind.nro");
        if (File.Exists(stale))
        {
            File.Delete(stale);
        }
        return Products.Where(p => retroRewind || p.Nro != "RetroRewind.nro")
            .Select(p => MakeNro(toolkit, work, dkp, output, p.Elf, p.Nro,
                Path.Combine(toolkit, "switch", "nro", p.Nacp))).ToList();
    }

    /// <summary>Another mod's program: linked as RetroRewind.elf, under its own name and title.</summary>
    public static string MakeModNro(string toolkit, string work, string dkp, string output, Mod mod)
    {
        var nacp = File.ReadAllBytes(Path.Combine(toolkit, "switch", "nro", "app-retrorewind.nacp"));
        // The title data starts with 16 languages of a 0x200-byte name and a 0x100-byte author.
        var title = System.Text.Encoding.UTF8.GetBytes($"DriftDroid: {mod.Name}");
        for (var language = 0; language < 16; language++)
        {
            var name = nacp.AsSpan(language * 0x300, 0x200);
            if (name[0] != 0)
            {
                name.Clear();
                title.CopyTo(name);
            }
        }
        var path = Path.Combine(work, "mod.nacp");
        File.WriteAllBytes(path, nacp);
        return MakeNro(toolkit, work, dkp, output, "RetroRewind.elf", mod.Nro, path);
    }

    private static string MakeNro(string toolkit, string work, string dkp, string output, string elf, string nro, string nacp)
    {
        var assets = Path.Combine(toolkit, "switch", "nro");
        var elf2nro = Path.Combine(dkp, "tools", "bin", OperatingSystem.IsWindows() ? "elf2nro.exe" : "elf2nro");
        var outDir = Path.Combine(output, "switch");
        Directory.CreateDirectory(outDir);
        if (SwitchIcon.HasCustom)
        {
            Log.Info("  using your own Switch icon");
        }
        var elfPath = Path.Combine(work, elf);
        if (!File.Exists(elfPath))
        {
            throw new BuildException($"{elf} was not built.");
        }
        var target = Path.Combine(outDir, nro);
        Proc.RunChecked($"Packing {nro}", elf2nro, new[]
        {
            elfPath, target,
            $"--icon={SwitchIcon.Resolve(Path.Combine(assets, "icon.jpg"))}",
            $"--nacp={nacp}",
            $"--romfsdir={Path.Combine(assets, "romfs")}",
        }, work);
        return target;
    }
}
