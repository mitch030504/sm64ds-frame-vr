// Tango's launcher without a window system: this stands in for Avalonia's X11 part and lets it draw into memory (Avalonia.Headless), which the panel in the
// headset shows (link.h, panel.c). What the hands and the keyboard do comes back the same way. The launcher itself is not changed for it.
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.MemoryMappedFiles;
using System.Linq;
using System.Reflection;
using System.Threading;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Dialogs;
using Avalonia.Headless;
using Avalonia.Input;
using Avalonia.Platform;
using Avalonia.Threading;

namespace Avalonia;

public static unsafe class AvaloniaX11PlatformExtensions
{
    const int W = 1440, H = 1080, Pictures = 4096, Events = 64;
    const BindingFlags Any = BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic;
    static uint* link;                       // Link in link.h: 0 front, 1 serial, 2 taken, 3 in, 4 out, from 8 on the events
    static MethodInfo[] calls = Array.Empty<MethodInfo>();
    static object? shown;
    static string before = "";
    static RawInputModifiers held;
    static long drawn;

    public static AppBuilder UseX11(this AppBuilder b)
    {
        var at = Environment.GetEnvironmentVariable("SM64DS_SCREEN") + "/screen";
        byte* p = null;
        MemoryMappedFile.CreateFromFile(at, FileMode.Open).CreateViewAccessor().SafeMemoryMappedViewHandle.AcquirePointer(ref p);
        link = (uint*)p;
        b.UseStandardRuntimePlatformSubsystem().UseHeadless(new AvaloniaHeadlessPlatformOptions { UseHeadlessDrawing = false, FrameBufferFormat = PixelFormat.Bgra8888 });
        b.UseManagedSystemDialogs();                                                                 // Avalonia's own window for choosing a file
        // not before: on a slow start the first post would make the timer's thread the one that owns the windows
        b.AfterSetup(_ => clock = new Timer(_ => Dispatcher.UIThread.Post(Step, DispatcherPriority.Input), null, 0, 10));
        return b;
    }
    static Timer? clock;

    static object Impl(TopLevel w) => typeof(TopLevel).GetProperty("PlatformImpl", Any)!.GetValue(w)!;
    static object? Call(Window w, string name, params object?[] a)
    {
        var impl = Impl(w);
        if (calls.Length == 0) calls = impl.GetType().GetInterfaces().First(x => x.Name == "IHeadlessWindow").GetMethods();
        return calls.First(m => m.Name == name).Invoke(impl, a);
    }

    // where a window stands on the panel: the middle, as large as fits
    static (double scale, int x, int y) Place(Window w)
    {
        var s = Math.Min(1.6, Math.Min(W / Math.Max(w.ClientSize.Width, 1), H / Math.Max(w.ClientSize.Height, 1)));
        return (s, (int)(W - w.ClientSize.Width * s) / 2, (int)(H - w.ClientSize.Height * s) / 2);
    }

    static void Step()
    {
        if (Application.Current?.ApplicationLifetime is not IClassicDesktopStyleApplicationLifetime life) return;
        try
        {
            var all = life.Windows.Where(w => w.IsVisible).ToList();
            if (all.Count == 0) return;
            foreach (var w in all)
            {
                if (w.WindowState == WindowState.Minimized) w.WindowState = WindowState.Normal;     // there is nothing here to bring it back with
                var s = Place(w).scale;
                if (Math.Abs(w.RenderScaling - s) > 0.001) Call(w, "SetRenderScaling", s);
            }
            for (; link[4] != Volatile.Read(ref link[3]); Volatile.Write(ref link[4], link[4] + 1))
            {
                var e = link + 8 + link[4] % Events * 4;
                if (e[0] == 0x10) { life.Shutdown(); return; }
                Input(all[^1], e[0], e[1], e[2]);
            }
            Draw(all);
        }
        catch (Exception e) when (e is not OutOfMemoryException) { if (before != e.Message) Console.Error.WriteLine("screen: " + (before = e.Message) + "\n" + e); }
    }

    static void Draw(List<Window> all)
    {
        if (Volatile.Read(ref link[2]) != link[1] && Environment.TickCount64 - drawn < 200) return;  // the panel has not taken the last one yet
        var top = Impl(all[^1]);
        // Headless keeps the last picture in a field and makes a new one for every change: the same object means that nothing is new
        var now = top.GetType().GetField("_lastRenderedFrame", Any)?.GetValue(top);
        if (now != null && ReferenceEquals(now, shown)) return;
        shown = now;
        var back = 1 - link[0] & 1;
        var px = (uint*)((byte*)link + Pictures) + back * W * H;
        new Span<uint>(px, W * H).Fill(0xFF10141Eu);
        foreach (var w in all)
        {
            using var b = (Media.Imaging.WriteableBitmap?)Call(w, "GetLastRenderedFrame");
            if (b == null) continue;
            var (_, x0, y0) = Place(w);
            using var f = b.Lock();
            int n = Math.Min(f.Size.Width, W - x0), rows = Math.Min(f.Size.Height, H - y0);
            for (var y = 0; y < rows; y++)
            {
                uint* from = (uint*)((byte*)f.Address + y * f.RowBytes), to = px + (y0 + y) * W + x0;
                for (var x = 0; x < n; x++) if (from[x] >> 24 != 0) to[x] = from[x] | 0xFF000000u;
            }
        }
        Volatile.Write(ref link[0], back);
        Volatile.Write(ref link[1], link[1] + 1);
        drawn = Environment.TickCount64;
    }

    static void Input(Window w, uint message, uint a, uint l)
    {
        var (s, x0, y0) = Place(w);
        var at = new Point(((l & 0xFFFF) - x0) / s, ((l >> 16) - y0) / s);
        switch (message)
        {
            case 0x200: Call(w, "MouseMove", at, held); break;
            case 0x201: Call(w, "MouseMove", at, held); held |= RawInputModifiers.LeftMouseButton; Call(w, "MouseDown", at, MouseButton.Left, held); break;
            case 0x202: held &= ~RawInputModifiers.LeftMouseButton; Call(w, "MouseUp", at, MouseButton.Left, held); break;
            case 0x20A: Call(w, "MouseWheel", last, new Vector(0, (int)a > 0 ? 1 : -1), held); break;
            case 0x100: case 0x101: Key(w, a, message == 0x100); break;
        }
        if (message is >= 0x200 and <= 0x202) last = at;
    }
    static Point last;

    // a Windows key number (keys.c)
    static void Key(Window w, uint vk, bool down)
    {
        var mod = vk switch { 0x10 => RawInputModifiers.Shift, 0x11 => RawInputModifiers.Control, 0x12 => RawInputModifiers.Alt, _ => RawInputModifiers.None };
        if (down) held |= mod; else held &= ~mod;
        var (key, text) = Named(vk, (held & RawInputModifiers.Shift) != 0);
        Call(w, down ? "KeyPress" : "KeyRelease", key, held, PhysicalKey.None, text);
        if (down && text != null && (held & (RawInputModifiers.Control | RawInputModifiers.Alt)) == 0) Call(w, "TextInput", text);
    }
    internal static (Key, string?) Named(uint vk, bool shift)
    {
        if (vk is >= 'A' and <= 'Z') return (Avalonia.Input.Key.A + (int)(vk - 'A'), ((char)(shift ? vk : vk + 32)).ToString());
        if (vk is >= '0' and <= '9') return (Avalonia.Input.Key.D0 + (int)(vk - '0'), (shift ? ")!@#$%^&*("[(int)(vk - '0')] : (char)vk).ToString());
        if (vk is >= 0x70 and <= 0x7B) return (Avalonia.Input.Key.F1 + (int)(vk - 0x70), null);
        (Key, string?) T(Key k, string both) => (k, both[shift ? 1 : 0].ToString());
        return vk switch
        {
            0x08 => (Avalonia.Input.Key.Back, null), 0x09 => (Avalonia.Input.Key.Tab, null), 0x0D => (Avalonia.Input.Key.Return, null), 0x1B => (Avalonia.Input.Key.Escape, null),
            0x10 => (Avalonia.Input.Key.LeftShift, null), 0x11 => (Avalonia.Input.Key.LeftCtrl, null), 0x12 => (Avalonia.Input.Key.LeftAlt, null), 0x20 => (Avalonia.Input.Key.Space, " "),
            0x21 => (Avalonia.Input.Key.PageUp, null), 0x22 => (Avalonia.Input.Key.PageDown, null), 0x23 => (Avalonia.Input.Key.End, null), 0x24 => (Avalonia.Input.Key.Home, null),
            0x25 => (Avalonia.Input.Key.Left, null), 0x26 => (Avalonia.Input.Key.Up, null), 0x27 => (Avalonia.Input.Key.Right, null), 0x28 => (Avalonia.Input.Key.Down, null), 0x2E => (Avalonia.Input.Key.Delete, null),
            0xBA => T(Avalonia.Input.Key.OemSemicolon, ";:"), 0xBB => T(Avalonia.Input.Key.OemPlus, "=+"), 0xBC => T(Avalonia.Input.Key.OemComma, ",<"), 0xBD => T(Avalonia.Input.Key.OemMinus, "-_"),
            0xBE => T(Avalonia.Input.Key.OemPeriod, ".>"), 0xBF => T(Avalonia.Input.Key.OemQuestion, "/?"), 0xC0 => T(Avalonia.Input.Key.OemTilde, "`~"), 0xDB => T(Avalonia.Input.Key.OemOpenBrackets, "[{"),
            0xDC => T(Avalonia.Input.Key.OemPipe, "\\|"), 0xDD => T(Avalonia.Input.Key.OemCloseBrackets, "]}"), 0xDE => T(Avalonia.Input.Key.OemQuotes, "'\""),
            _ => (Avalonia.Input.Key.None, null),
        };
    }
}
