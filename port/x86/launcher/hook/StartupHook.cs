// Two things for Tango's launcher on Linux.
//  * Loaded by .NET before it (DOTNET_STARTUP_HOOKS): the launcher works on the folder it stands in; here its own files stand apart from the
//    game's, so SM64DS_KIT says which folder is the game's.
//  * As a program, hook.dll LAUNCHER.dll: the few places that ask for Windows, and work here through winlibs.c, no longer ask, and the names
//    build\assets\... and the updater's paths get the slashes of Linux. Every change keeps its length.
using System;
using System.IO;
using System.Linq;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Reflection.PortableExecutable;

internal static class StartupHook
{
    public static void Initialize()
    {
        var kit = Environment.GetEnvironmentVariable("SM64DS_KIT");
        if (!string.IsNullOrEmpty(kit)) AppContext.SetData("APP_CONTEXT_BASE_DIRECTORY", kit.TrimEnd('/') + "/");
    }

    static readonly string[] Open = { "TokenStore.get_CanStore", "PadReader.Get", "LauncherMusic.set_Playing", "MediaFoundation.Available", "ShellLink.Write" };

    static int Main(string[] args)
    {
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
                if (m.RelativeVirtualAddress == 0 || md.GetString(m.Name) is var name && !Open.Contains(md.GetString(t.Name) + "." + name) && name != "ApplyZipTo") continue;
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
        Console.WriteLine($"{done} of {Open.Length} places opened, {slashes} of 4 slashes turned, {names} of 9 names");
        return done == Open.Length && slashes == 4 && names == 9 ? 0 : 1;
    }
}
