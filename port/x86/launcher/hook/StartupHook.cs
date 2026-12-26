// Three things for Tango's launcher on Linux.
//  * Loaded by .NET before it (DOTNET_STARTUP_HOOKS): the launcher works on the folder it stands in; here its own files stand apart from the
//    game's, so SM64DS_KIT says which folder is the game's.
//  * Loaded like that it also does what the launcher leaves to Windows: "add to Steam", and F6 for a report, which stays on the headset.
//  * As a program, hook.dll LAUNCHER.dll: the few places that ask for Windows, and work here through winlibs.c, no longer ask, and the names
//    build\assets\... and the updater's paths get the slashes of Linux. Every change keeps its length.
using System;
using System.IO;
using System.Linq;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Reflection;
using System.Reflection.PortableExecutable;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Threading.Tasks;

internal static class StartupHook
{
    public static void Initialize()
    {
        var kit = Environment.GetEnvironmentVariable("SM64DS_KIT");
        if (!string.IsNullOrEmpty(kit)) AppContext.SetData("APP_CONTEXT_BASE_DIRECTORY", kit.TrimEnd('/') + "/");
        if (Environment.GetEnvironmentVariable("LIBGL_KOPPER_DRI2") != null) DrawOnChip();
        if (Root == null) return;
        Environment.SetEnvironmentVariable("SM64DS_F6_PID", Environment.ProcessId.ToString());       // win_ui.c, report_key
        f6 = PosixSignalRegistration.Create((PosixSignal)10, c => { c.Cancel = true; OnScreen(() => _ = Report()); });
        if (!File.Exists(Root + Adds)) return;                                                       // the Quest: no Steam
        Environment.SetEnvironmentVariable("SM64DS_STEAM_DIR", Root + "/cache/steam");
        Directory.CreateDirectory(Root + "/cache/steam/userdata/1");
        if (System.Reflection.Assembly.GetEntryAssembly()?.GetType("SM64DSLauncher.Ava.SteamShortcut")?.GetProperty("IsSteamRunning") is { } asks) asks.SetValue(null, (Func<bool>)AddToSteam);
        else Console.Error.WriteLine("add to Steam: not found in this launcher");
    }

    // The headset's screen (screen.sh) is an X server without GLX, so Avalonia would draw on the processor: 10 pictures a second. EGL does reach the graphics
    // chip there, with what start.sh sets for Mesa. Mesa has read that from the process itself; what is taken away here only the programs started later miss.
    static void DrawOnChip()
    {
        foreach (var name in new[] { "LIBGL_KOPPER_DRI2", "MESA_LOADER_DRIVER_OVERRIDE", "MESA_VK_WSI_DEBUG", "DISABLE_GAMESCOPE_WSI" }) Environment.SetEnvironmentVariable(name, null);
        try
        {
            var x11 = Assembly.Load("Avalonia.X11");
            Type kind = x11.GetType("Avalonia.X11PlatformOptions", true)!, mode = x11.GetType("Avalonia.X11RenderingMode", true)!;
            var modes = Array.CreateInstance(mode, 2);
            modes.SetValue(Enum.Parse(mode, "Egl"), 0); modes.SetValue(Enum.Parse(mode, "Software"), 1);
            var options = Activator.CreateInstance(kind)!;
            kind.GetProperty("RenderingMode")!.SetValue(options, modes);
            var all = Assembly.Load("Avalonia.Base").GetType("Avalonia.AvaloniaLocator", true)!.GetProperty("CurrentMutable", Any)!.GetValue(null)!;
            var bind = all.GetType().GetMethods(Any).First(m => m.Name == "Bind" && m.IsGenericMethod).MakeGenericMethod(kind).Invoke(all, null)!;
            bind.GetType().GetMethods(Any).First(m => m.Name == "ToConstant").MakeGenericMethod(kind).Invoke(bind, new[] { options });
        }
        catch (Exception e) { Console.Error.WriteLine("the launcher draws on the processor: " + e); }
    }

    const string Adds = "/src/port/x86/launcher/add-to-steam.sh";
    static readonly string? Root = Environment.GetEnvironmentVariable("SM64DS_VR_ROOT");
    static PosixSignalRegistration? f6;
    static bool open;
    const BindingFlags Any = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
    static object? Get(object of, string name) => (of.GetType().GetProperty(name, Any)?.GetValue(of)) ?? of.GetType().GetField(name, Any)?.GetValue(of);
    static Type Of(string name) => AppDomain.CurrentDomain.GetAssemblies().Select(a => a.GetType(name)).First(t => t != null)!;

    // Its "add to Steam" writes into Steam's own file and wants Steam closed, which it never is on the headset. Here the question whether Steam runs does
    // the work (add-to-steam.sh), and what it writes after that goes into a folder that Steam does not know.
    static bool AddToSteam()
    {
        var made = Root + "/cache/steam/userdata/1";
        if (Directory.Exists(made)) Directory.Delete(made, true);
        using var p = Process.Start(new ProcessStartInfo(Root + Adds) { RedirectStandardOutput = true })!;
        var said = p.StandardOutput.ReadToEnd().Trim();
        p.WaitForExit();
        var ok = p.ExitCode == 0;
        if (ok) Directory.CreateDirectory(made);                                                     // or it finds no user, and says so at the end of its page
        Process.Start("zenity", new[] { ok ? "--info" : "--error", "--no-markup", "--width=480", "--title=SM64DS VR", "--text=" + (ok ? "It is in your Steam library." : said.Split('\n')[^1]) });
        return false;
    }

    static void OnScreen(Action what)
    {
        var d = Of("Avalonia.Threading.Dispatcher");
        var post = d.GetMethods().First(m => m.Name == "Post" && m.GetParameters() is { Length: 2 } a && a[0].ParameterType == typeof(Action));
        post.Invoke(d.GetProperty("UIThread")!.GetValue(null), new[] { what, Activator.CreateInstance(post.GetParameters()[1].ParameterType) });
    }

    // HomeController.ReportProblemAsync, but Tango gets nothing: what goes wrong here is most likely ours. The player can add the file to an issue.
    static async Task Report()
    {
        if (open) return;
        open = true;
        try
        {
            object window = Get(Get(Of("Avalonia.Application").GetProperty("Current")!.GetValue(null)!, "ApplicationLifetime")!, "MainWindow")!, home = Get(window, "_home")!;
            var state = (string)home.GetType().GetMethod("DescribeGameState", Any)!.Invoke(home, null)!;
            var ask = Of("SM64DSLauncher.Ava.Home.HomeDialogs").GetMethod("ReportNote")!.Invoke(null, null)!;
            void Say(string what, object words) => ask.GetType().GetProperty(what)!.SetValue(ask, words);
            Say("Message", "What happened? (optional)\n\nThe report is a file on this headset. Nothing is sent.");
            Say("AutoText", (Func<int, string>)(s => $"Saves itself in {s}s. Type to pause."));
            Say("AutoPausedText", "Waits while you type. Press Save when ready.");
            foreach (var b in (Array)Get(ask, "Buttons")!) if ((string)Get(b, "Id")! == "send") b.GetType().GetProperty("Label")!.SetValue(b, "Save");
            var asked = (Task)window.GetType().GetInterface("SM64DSLauncher.Ava.Home.IHomeView")!.GetMethod("AskAsync")!.Invoke(window, new[] { ask })!;
            await asked;
            var note = Get(asked, "Result")!;
            if ((string)Get(note, "Button")! != "send") return;
            object crash = Get(Get(home, "_l")!, "Crash")!;
            var zip = (string)crash.GetType().GetMethod("WriteManualReport")!.Invoke(crash, new object[] { ((string?)Get(note, "Text") ?? "").Trim(), state })!;
            Directory.CreateDirectory(Root + "/reports");
            var kept = Root + "/reports/" + Path.GetFileName(zip);
            File.Move(zip, kept, true);                                                              // away from where the launcher sends them from
            window.GetType().GetInterface("SM64DSLauncher.Ava.Home.IHomeView")!.GetMethod("SetStatus")!.Invoke(window, new object[] { "Report saved, not sent: " + kept });
        }
        catch (Exception e) { Console.Error.WriteLine("report: " + e); }
        finally { open = false; }
    }

    static readonly string[] Open = { "TokenStore.get_CanStore", "PadReader.Get", "LauncherMusic.set_Playing", "MediaFoundation.Available", "ShellLink.Write" };

    static int Main(string[] args)
    {
        var open = Open.Where(n => n != "MediaFoundation.Available" || Environment.GetEnvironmentVariable("SM64DS_NO_VIDEO") == null).ToArray();    // Android: no video.c there
        var bytes = File.ReadAllBytes(args[0]);
        using var pe = new PEReader(new MemoryStream(bytes));
        var md = pe.GetMetadataReader();
        var ask = Enumerable.Range(1, md.GetTableRowCount(TableIndex.MemberRef))
            .Where(i => { var m = md.GetMemberReference(MetadataTokens.MemberReferenceHandle(i));
                          return md.GetString(m.Name) == "IsWindows" && m.Parent.Kind == HandleKind.TypeReference; }).Select(i => 0x0A000000 | i).ToHashSet();
        int done = 0, slashes = 0, names = 0;
        foreach (var t in md.TypeDefinitions.Select(md.GetTypeDefinition))
            foreach (var m in t.GetMethods().Select(md.GetMethodDefinition))
            {
                if (m.RelativeVirtualAddress == 0 || md.GetString(m.Name) is var name && !open.Contains(md.GetString(t.Name) + "." + name) && name != "ApplyZipTo") continue;
                var s = pe.PEHeaders.SectionHeaders[pe.PEHeaders.GetContainingSectionIndex(m.RelativeVirtualAddress)];
                var at = m.RelativeVirtualAddress - s.VirtualAddress + s.PointerToRawData;
                var size = pe.GetMethodBody(m.RelativeVirtualAddress).Size;
                if (name == "ApplyZipTo")
                {
                    for (var i = at; i + 4 <= at + size; i++)
                        if (bytes[i] == 0x1F && bytes[i + 1] == '/' && bytes[i + 2] == 0x1F && bytes[i + 3] == '\\') { bytes[i + 1] = (byte)'\\'; bytes[i + 3] = (byte)'/'; i += 3; slashes++; }    // Replace('/', '\\') turned round
                        else if (bytes[i] == 0x1F && bytes[i + 1] == '\\') { bytes[i + 1] = (byte)'/'; slashes++; }                                                                               // TrimStart('\\')
                    continue;
                }
                for (var i = at; i + 5 <= at + size; i++)
                    if (bytes[i] == 0x28 && ask.Contains(BitConverter.ToInt32(bytes, i + 1)))    // call bool OperatingSystem.IsWindows() -> true
                    {
                        bytes[i] = 0x17; bytes[i + 1] = bytes[i + 2] = bytes[i + 3] = bytes[i + 4] = 0; done++; i += 4;
                    }
            }
        foreach (var way in new[] { @"build\assets\", @"extracted\dsd\files\data\" })
        {
            byte[] from = System.Text.Encoding.Unicode.GetBytes(way), to = System.Text.Encoding.Unicode.GetBytes(way.Replace('\\', '/'));
            for (int i = 0, k; (k = bytes.AsSpan(i).IndexOf(from)) >= 0; i += k + from.Length) { to.CopyTo(bytes, i + k); names++; }
        }
        File.WriteAllBytes(args[0], bytes);
        Console.WriteLine($"{done} of {open.Length} places opened, {slashes} of 4 slashes turned, {names} of 9 names");
        return done == open.Length && slashes == 4 && names == 9 ? 0 : 1;
    }
}
