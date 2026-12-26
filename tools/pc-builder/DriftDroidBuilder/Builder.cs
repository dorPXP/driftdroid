using System.Text.RegularExpressions;
using System.Text;
using System.Globalization;
using System.IO.Compression;
using System.Text.Json;

namespace DriftDroidBuilder;

/// <param name="RetroRewind">Also build Retro Rewind (the second game: libGameCombined.so,
/// RetroRewind.nro). Without it the build is quicker; its code is still fetched and translated,
/// because the base game's translation depends on it.</param>
/// <param name="RetroRewindVersion">Build for this Retro Rewind release instead of the newest.</param>
/// <param name="Mods">Other mods to make, each from the player's own download (Mods.cs).</param>
/// <param name="BaseGame">Make the original game (and Retro Rewind). Off to add only mods to a
/// DriftDroid that has them already.</param>
public sealed record BuildRequest(string Disc, bool Android, bool Switch, bool RetroRewind, string? RetroRewindVersion,
    IReadOnlyList<(Mod Mod, string Source)> Mods, bool BaseGame = true);

/// <param name="RetroRewind">The Retro Rewind code built in; null when the original game was not made.</param>
public sealed record BuildResult(string? AndroidPack, List<string> SwitchFiles, RetroRewindSource.Code? RetroRewind,
    List<string> ModPacks);

/// <summary>
/// One build from a disc image to the finished files, shared by the window and the command line.
/// Progress goes out through <see cref="Log"/>; <see cref="Cancel"/> stops it.
/// </summary>
public static class Builder
{
    public const string Version = "1.4.2";

    public static string BaseDir => AppContext.BaseDirectory;
    public static string ToolkitDir => Path.Combine(BaseDir, "toolkit");
    public static string WorkDir => Path.Combine(BaseDir, "work");
    public static string OutputDir => Path.Combine(BaseDir, "output");
    public static string CacheDir => Path.Combine(BaseDir, "downloads");
    public static string LogPath => Path.Combine(BaseDir, "builder-log.txt");

    public sealed record ToolkitInfo(string Id, string Version);

    public static ToolkitInfo ReadToolkitInfo()
    {
        var path = Path.Combine(ToolkitDir, "toolkit.json");
        if (!File.Exists(path))
        {
            throw new BuildException(I18n.T("The 'toolkit' folder is missing. Unpack the whole DriftDroid Builder download, not just the program."));
        }
        using var doc = JsonDocument.Parse(File.ReadAllText(path));
        return new ToolkitInfo(doc.RootElement.GetProperty("id").GetString()!, doc.RootElement.GetProperty("version").GetString()!);
    }

    /// <summary>Problems with where the builder was unpacked, which no choice in the window fixes.</summary>
    public static void CheckInstall()
    {
        ReadToolkitInfo();
        if (BaseDir.Any(c => c > 127))
        {
            throw new BuildException(
                $"The builder's folder path has characters the compilers may not handle ({BaseDir}).\n" +
                "Move the whole DriftDroid Builder folder somewhere like C:\\DriftDroidBuilder and run it from there.");
        }
    }

    public sealed record DiscCheck(bool Ok, string Title, string Detail);

    /// <summary>Whether a disc image is one the builder can use, in words for the player.</summary>
    public static DiscCheck CheckDisc(string path)
    {
        try
        {
            using var disc = new WiiDisc(path);
            var dol = Files.Sha256(disc.ReadMainDol());
            var rel = Files.Sha256(disc.ReadFile("rel/StaticR.rel"));
            if (dol == Translation.MainDolSha256 && rel == Translation.StaticRelSha256)
            {
                return new DiscCheck(true, "Mario Kart Wii (PAL): ready", Path.GetFileName(path));
            }
            return new DiscCheck(false, "This disc can't be used",
                "DriftDroid needs an unmodified PAL (European) Mario Kart Wii disc, game ID RMCP01.");
        }
        catch (BuildException e)
        {
            return new DiscCheck(false, "This file can't be read", e.Message);
        }
        catch (IOException e)
        {
            return new DiscCheck(false, "This file can't be read", e.Message);
        }
        catch (UnauthorizedAccessException e)
        {
            return new DiscCheck(false, "This file can't be opened", e.Message);
        }
    }

    public static bool SwitchCompilerInstalled()
    {
        try
        {
            Toolchains.Switch();
            return true;
        }
        catch (BuildException)
        {
            return false;
        }
    }

    /// <summary>Free space the build needs, in GB: translation about 1 GB, each platform 3-5 GB of
    /// objects, the Android compiler 3 GB. With only mods, each platform's files are deleted before
    /// the next is built, so just the bigger one counts.</summary>
    public static long NeededGb(bool android, bool nswitch, bool baseGame = true) => 2 + (baseGame
        ? (android ? 8L : 0) + (nswitch ? 6L : 0)
        : android ? 8L : nswitch ? 6L : 0);

    public static long FreeGb() =>
        new DriveInfo(Path.GetPathRoot(Path.GetFullPath(BaseDir))!).AvailableFreeSpace / (1L << 30);

    public static bool SkipSpaceCheck => Environment.GetEnvironmentVariable("DRIFTDROID_SKIP_SPACE_CHECK") == "1";

    public static long WorkFolderBytes()
    {
        if (!Directory.Exists(WorkDir))
        {
            return 0;
        }
        try
        {
            return Directory.EnumerateFiles(WorkDir, "*", SearchOption.AllDirectories).Sum(f => new FileInfo(f).Length);
        }
        catch (IOException)
        {
            return 0;
        }
    }

    public static async Task<BuildResult> RunAsync(BuildRequest request)
    {
        Log.Info($"DriftDroid Builder {Version}");
        Log.Info("Makes the game code for DriftDroid from your own Mario Kart Wii disc (PAL).");
        Log.Info("Nothing is uploaded anywhere; everything happens on this computer.\n");

        CheckInstall();
        var info = ReadToolkitInfo();
        if (!request.BaseGame && request.Mods.Count == 0)
        {
            throw new BuildException("There is nothing to make: choose the original game, a mod or both.");
        }
        // Found out now rather than after an hour of building the rest.
        foreach (var (mod, source) in request.Mods)
        {
            using var check = new ModSource(mod, source);
        }
        var needed = NeededGb(request.Android, request.Switch, request.BaseGame);
        var free = FreeGb();
        if (free < needed && !SkipSpaceCheck)
        {
            throw new BuildException($"Not enough free disk space: about {needed} GB is needed and {free} GB is free on this drive.");
        }

        var number = 0;
        var repo = Path.Combine(WorkDir, "repo");
        Log.Step(Stage.Prepare, $"{++number}. Preparing");
        if (Directory.Exists(WorkDir))
        {
            Directory.Delete(WorkDir, recursive: true);
        }
        Files.CopyDirectory(Path.Combine(ToolkitDir, "repo"), repo);
        Cancel.ThrowIfRequested();

        Log.Step(Stage.Disc, $"{++number}. Reading your disc");
        Translation.ExtractGameFiles(request.Disc, repo);
        Cancel.ThrowIfRequested();

        Directory.CreateDirectory(OutputDir);
        var jobs = CompileJobs();
        string? pack = null;
        var nros = new List<string>();
        RetroRewindSource.Code? retroRewind = null;
        if (request.BaseGame)
        {
            (pack, nros, retroRewind) = await BuildBaseGameAsync(request, repo, jobs, info, () => ++number);
        }

        var modPacks = new List<string>();
        if (request.Mods.Count > 0)
        {
            Log.Step(Stage.Mods, $"{++number}. Building the mods");
            if (request.BaseGame)
            {
                // Finished with; the mods need the space.
                DeleteFolder(Path.Combine(WorkDir, "android"));
                DeleteFolder(Path.Combine(WorkDir, "switch"));
            }
            foreach (var (mod, source) in request.Mods)
            {
                await BuildModAsync(request, mod, source, jobs, info, modPacks, nros);
            }
        }

        Log.Step(Stage.Done, "Done");
        if (pack != null)
        {
            Log.Info("Android: copy the game pack .zip to your phone, open DriftDroid and tap \"Import game pack\".");
        }
        if (modPacks.Count > 0)
        {
            Log.Info("Android mods: copy the mod pack .zip and the mod's own download to your phone, and tap \"Import game pack\" for the mod pack.");
        }
        if (request.Switch)
        {
            if (request.BaseGame)
            {
                Log.Info("Switch: copy DriftDroid.nro to /switch/ on the SD card.");
            }
            if (nros.Any(f => Path.GetFileName(f) != "DriftDroid.nro"))
            {
                Log.Info("Switch: copy the other .nro files to /switch/WiiCompiled/ on the SD card.");
            }
            if (request.Mods.Count > 0)
            {
                Log.Info("Switch mods: unpack each mod's own download onto the SD card, as for a Wii.");
            }
        }
        Log.Info("You can delete the 'work' folder now to free space.");
        return new BuildResult(pack, nros, retroRewind, modPacks);
    }

    private static void DeleteFolder(string path)
    {
        if (Directory.Exists(path))
        {
            Directory.Delete(path, recursive: true);
        }
    }

    /// <summary>One mod, start to finish in a work folder of its own: with another mod's changes in it
    /// the original game's code comes out different too, so nothing is shared with the other games.</summary>
    private static async Task BuildModAsync(BuildRequest request, Mod mod, string source, int jobs, ToolkitInfo info,
        List<string> packs, List<string> nros)
    {
        Log.Info($"\n{mod.Name} {mod.Release}");
        var work = Path.Combine(WorkDir, mod.Id);
        var repo = Path.Combine(work, "repo");
        Files.CopyDirectory(Path.Combine(ToolkitDir, "repo"), repo);
        Translation.ExtractGameFiles(request.Disc, repo);
        using (var files = new ModSource(mod, source))
        {
            files.CopyTo(repo);
        }
        Cancel.ThrowIfRequested();
        Translation.Run(Path.Combine(ToolkitDir, "translator"), repo, mod);

        if (request.Android)
        {
            Log.Info($"  building {mod.Name} for Android...");
            var llvm = await Toolchains.AndroidAsync(CacheDir);
            var dir = Path.Combine(work, "android");
            Files.CopyDirectory(Path.Combine(ToolkitDir, "android", "prebuilt"), dir);
            BuildModProgram("android", repo, dir, llvm, jobs);
            var pack = Path.Combine(OutputDir, $"DriftDroid-{mod.FileName}-{info.Version}.zip");
            await WritePackAsync(pack, dir, llvm, new[] { ("libRetroRewind.so", mod.Library) }, new
            {
                toolkit = info.Id,
                version = info.Version,
                mod = new
                {
                    id = mod.Id,
                    name = mod.Name,
                    release = mod.Release,
                    library = mod.Library,
                    folder = mod.Folder,
                    xml = mod.Xml,
                    codeSha256 = mod.CodeSha256,
                },
            });
            packs.Add(pack);
            DeleteFolder(dir);
            Log.Info($"\n{mod.Name} for Android ready:\n  {pack}");
        }
        if (request.Switch)
        {
            Log.Info($"  building {mod.Name} for Switch...");
            var dkp = Toolchains.Switch();
            var dir = Path.Combine(work, "switch");
            Files.CopyDirectory(Path.Combine(ToolkitDir, "switch", "prebuilt"), dir);
            BuildModProgram("switch", repo, dir, dkp, jobs);
            var nro = SwitchPackaging.MakeModNro(ToolkitDir, dir, dkp, OutputDir, mod);
            nros.Add(nro);
            Log.Info($"\n{mod.Name} for Switch ready:\n  {nro}");
        }
        DeleteFolder(work);
    }

    /// <summary>Compiles and links the program with mod code in it, and nothing else.</summary>
    private static void BuildModProgram(string platform, string repo, string dir, string toolchain, int jobs)
    {
        var plan = BuildPlan.Load(Path.Combine(ToolkitDir, platform, "plan.json"));
        var runner = new PlanRunner(plan, repo, dir, toolchain, Path.Combine(ToolkitDir, "pgo"))
        {
            SkipGroup = id => id.StartsWith("WiiCompiled.dir:", StringComparison.Ordinal) ||
                              id.StartsWith("mkw_base_sensitive.dir:", StringComparison.Ordinal),
            SkipStep = output => output is "libWiiCompiled.so" or "libGameCombined.so" or "WiiCompiled.elf",
        };
        runner.Compile(jobs);
        Log.Progress("Linking", null);
        runner.RunSteps("", "");
    }

    /// <summary>The original game with (when asked for) Retro Rewind, for every chosen platform.</summary>
    private static async Task<(string? Pack, List<string> Nros, RetroRewindSource.Code RetroRewind)> BuildBaseGameAsync(
        BuildRequest request, string repo, int jobs, ToolkitInfo info, Func<int> next)
    {
        Log.Step(Stage.RetroRewind, $"{next()}. Getting Retro Rewind's game code");
        var retroRewind = await Translation.FetchRetroRewindCodeAsync(repo, CacheDir, request.RetroRewindVersion);
        Cancel.ThrowIfRequested();

        Log.Step(Stage.Translate, $"{next()}. Translating the game code (15-40 minutes)");
        Translation.Run(Path.Combine(ToolkitDir, "translator"), repo);

        string? pack = null;
        var nros = new List<string>();
        if (request.Android)
        {
            Log.Step(Stage.Android, $"{next()}. Building for Android (30-90 minutes)");
            var llvm = await Toolchains.AndroidAsync(CacheDir);
            pack = await BuildAndroidAsync(repo, Path.Combine(WorkDir, "android"), llvm, jobs, info,
                request.RetroRewind ? retroRewind : null);
            Log.Info($"\nAndroid game pack ready:\n  {pack}");
        }
        if (request.Switch)
        {
            Log.Step(Stage.Switch, $"{next()}. Building for Switch (30-90 minutes)");
            var dkp = Toolchains.Switch();
            var laterUpdates = await LaterConsoleUpdatesAsync(repo, retroRewind);
            nros = BuildSwitch(repo, Path.Combine(WorkDir, "switch"), dkp, jobs, request.RetroRewind, retroRewind.Sha256,
                laterUpdates);
            Log.Info("\nSwitch files ready:\n  " + string.Join("\n  ", nros));
        }

        return (pack, nros, retroRewind);
    }

    private static int CompileJobs()
    {
        if (int.TryParse(Environment.GetEnvironmentVariable("DRIFTDROID_JOBS"), out var forced) && forced > 0)
        {
            return forced;
        }
        var ramGb = GC.GetGCMemoryInfo().TotalAvailableMemoryBytes / (1L << 30);
        // A big translated file can take about 2.5 GB of memory to compile.
        var byRam = (int)Math.Max(1, ramGb / 3);
        return Math.Clamp(Math.Min(Environment.ProcessorCount, byRam), 1, 16);
    }

    // What only Retro Rewind needs: its compile groups (mkw_retro_sensitive, mkw_retro_rewind_functions,
    // RetroRewind.dir) and its libraries.
    private static bool RetroRewindGroup(string id) => id.Contains("retro", StringComparison.OrdinalIgnoreCase);

    private static bool RetroRewindOutput(string output) =>
        output is "libRetroRewind.so" or "libGameCombined.so" or "RetroRewind.elf";

    private static PlanRunner Runner(BuildPlan plan, string repo, string dir, string toolchain, bool retroRewind) =>
        new(plan, repo, dir, toolchain, Path.Combine(ToolkitDir, "pgo"))
        {
            SkipGroup = id => !retroRewind && RetroRewindGroup(id),
            SkipStep = output => !retroRewind && RetroRewindOutput(output),
        };

    /// <param name="retroRewind">The Retro Rewind code built in, or null when it is left out.</param>
    private static async Task<string> BuildAndroidAsync(string repo, string dir, string llvm, int jobs, ToolkitInfo info,
        RetroRewindSource.Code? retroRewind)
    {
        Log.Info("  copying the prebuilt parts...");
        Files.CopyDirectory(Path.Combine(ToolkitDir, "android", "prebuilt"), dir);
        var plan = BuildPlan.Load(Path.Combine(ToolkitDir, "android", "plan.json"));
        var runner = Runner(plan, repo, dir, llvm, retroRewind != null);
        Log.Info($"  compiling the game code with {jobs} parallel jobs...");
        runner.Compile(jobs);
        var bin = Path.Combine(llvm, "bin");
        Log.Progress("Linking", null);
        runner.RunSteps(Path.Combine(bin, "llvm-objcopy"), Path.Combine(bin, "llvm-nm"));

        Log.Info("  packing...");
        Log.Progress("Packing the game pack", null);
        var pack = Path.Combine(OutputDir, $"DriftDroid-GamePack-{info.Version}.zip");
        var libs = retroRewind != null ? new[] { "libWiiCompiled.so", "libGameCombined.so" } : new[] { "libWiiCompiled.so" };
        await WritePackAsync(pack, dir, llvm, libs.Select(l => (l, l)), new
        {
            toolkit = info.Id,
            version = info.Version,
            retroRewind = retroRewind?.Version,
            retroRewindCodeSha256 = retroRewind?.Sha256,
        });
        return pack;
    }

    /// <summary>A zip for the Android app: the built libraries, stripped, and what they are.</summary>
    private static async Task WritePackAsync(string pack, string dir, string llvm,
        IEnumerable<(string Built, string Packed)> libraries, object manifest)
    {
        var strip = Path.Combine(llvm, "bin", OperatingSystem.IsWindows() ? "llvm-strip.exe" : "llvm-strip");
        if (File.Exists(pack))
        {
            File.Delete(pack);
        }
        using var zip = ZipFile.Open(pack, ZipArchiveMode.Create);
        foreach (var (built, packed) in libraries)
        {
            var stripped = Path.Combine(dir, "stripped-" + built);
            Proc.RunChecked($"Stripping {built}", strip, new[] { "--strip-unneeded", built, "-o", stripped }, dir);
            zip.CreateEntryFromFile(stripped, packed, CompressionLevel.Optimal);
            // For development: the library with its symbols, to read a phone's crash report with.
            if (Environment.GetEnvironmentVariable("DRIFTDROID_KEEP_SYMBOLS") is { Length: > 0 } symbols)
            {
                Directory.CreateDirectory(symbols);
                File.Copy(Path.Combine(dir, built), Path.Combine(symbols, packed), overwrite: true);
            }
        }
        await using var writer = new StreamWriter(zip.CreateEntry("driftdroid-pack.json").Open());
        await writer.WriteAsync(JsonSerializer.Serialize(manifest));
    }

    /// <summary>The Retro Rewind updates this Switch build is made for that its prebuilt downloader
    /// does not know: those after the release it was shipped with. With them the console can
    /// fetch the matching files itself. If they cannot be described, the build goes on and the
    /// launcher asks for that release's files to be copied by hand.</summary>
    private static async Task<List<RetroRewindSource.ConsoleUpdate>> LaterConsoleUpdatesAsync(string repo,
        RetroRewindSource.Code built)
    {
        var downloader = File.ReadAllText(Path.Combine(repo, "runtime", "src", "retro_rewind_download.cpp"));
        var version = Regex.Match(downloader, "kLatestVersion = \"([0-9.]+)\"");
        var code = Regex.Match(downloader, "\\.codePulSha256 = \"([0-9a-f]{64})\"");
        if (!version.Success || !code.Success)
        {
            throw new BuildException("The toolkit's Retro Rewind downloader has no release written in it.");
        }
        if (System.Version.Parse(built.Version) <= System.Version.Parse(version.Groups[1].Value))
        {
            return new List<RetroRewindSource.ConsoleUpdate>();
        }
        try
        {
            var updates = await RetroRewindSource.ConsoleUpdatesAsync(version.Groups[1].Value, code.Groups[1].Value,
                built.Version);
            Log.Info($"  the Switch will be able to download Retro Rewind {built.Version} ({updates.Count} update(s) after {version.Groups[1].Value})");
            return updates;
        }
        catch (BuildException e)
        {
            Log.Info($"  note: the Switch will not be able to download Retro Rewind {built.Version} itself ({e.Message}). Copy that release's RetroRewind6 folder to the SD card.");
            return new List<RetroRewindSource.ConsoleUpdate>();
        }
    }

    /// <summary>Puts the SHA-256 of the Code.pul just translated into both Switch programs, so
    /// their launcher only starts Retro Rewind with that release's files on the SD card
    /// (runtime/include/retro_pack_state.h), and the later releases their downloader needs to
    /// know about. One copy per program's own code folder: the shared library is not linked
    /// whole, and each program links only its own of these two. Empty on other platforms, which
    /// also compile whatever is in these folders.</summary>
    private static void WriteRetroCodeIdentity(string repo, string codeSha256,
        List<RetroRewindSource.ConsoleUpdate> laterUpdates)
    {
        var source = new StringBuilder();
        source.Append("// Written by DriftDroid Builder.\n#if defined(__SWITCH__)\n#include \"retro_rewind_download.h\"\n");
        source.Append($"extern \"C\" const char* RuntimeBuiltRetroCodeSha256() {{ return \"{codeSha256}\"; }}\n");
        if (laterUpdates.Count > 0)
        {
            source.Append("static const RetroRewindDownload::Release kLaterReleases[] = {\n");
            foreach (var u in laterUpdates)
            {
                source.Append(CultureInfo.InvariantCulture,
                    $"    {{\"{u.Version}\", \"{u.Host}\", \"{u.Path}\", {u.ArchiveBytes}ull, {u.TableOffset}ull, {u.TableBytes}u,\n     \"{u.TableSha256}\",\n     \"{u.CodeSha256}\", {u.UnpackedBytes}ull}},\n");
            }
            source.Append("};\n");
            source.Append("extern \"C\" const RetroRewindDownload::Release* RuntimeExtraRetroReleases(unsigned* count) {\n");
            source.Append($"    *count = {laterUpdates.Count}u;\n    return kLaterReleases;\n}}\n");
        }
        source.Append("#endif\n");
        foreach (var folder in new[] { "base_portable_sensitive", "retro_portable_sensitive" })
        {
            var dir = Path.Combine(repo, "generated", "build_shards", folder);
            Directory.CreateDirectory(dir);
            File.WriteAllText(Path.Combine(dir, "retro_code_identity.cpp"), source.ToString());
        }
    }

    private static List<string> BuildSwitch(string repo, string dir, string dkp, int jobs, bool retroRewind,
        string retroCodeSha256, List<RetroRewindSource.ConsoleUpdate> laterUpdates)
    {
        WriteRetroCodeIdentity(repo, retroCodeSha256, laterUpdates);
        Log.Info("  copying the prebuilt parts...");
        Files.CopyDirectory(Path.Combine(ToolkitDir, "switch", "prebuilt"), dir);
        var plan = BuildPlan.Load(Path.Combine(ToolkitDir, "switch", "plan.json"));
        var runner = Runner(plan, repo, dir, dkp, retroRewind);
        Log.Info($"  compiling the game code with {jobs} parallel jobs...");
        runner.Compile(jobs);
        Log.Progress("Linking", null);
        runner.RunSteps("", "");
        Log.Progress("Packing the .nro files", null);
        return SwitchPackaging.MakeNros(ToolkitDir, dir, dkp, OutputDir, retroRewind);
    }
}
