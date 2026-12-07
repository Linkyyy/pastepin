using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Windows.Input;
using System.Windows.Interop;

namespace Pastepin;

internal enum Tool
{
    Region,
    Window,
    Display,
    Color,
    Scroll,
    RecordRegion,
    RecordWindow,
    RecordDisplay
}

internal sealed record ToolCommand(Tool Tool, string Title, Key DefaultKey)
{
    public static readonly ToolCommand[] All =
    [
        new(Tool.Region, "区域截图", Key.F1),
        new(Tool.Window, "窗口截图", Key.F2),
        new(Tool.Display, "显示器截图", Key.F3),
        new(Tool.Color, "屏幕取色", Key.F4),
        new(Tool.Scroll, "滚动长截图", Key.F5),
        new(Tool.RecordRegion, "区域录制", Key.F6),
        new(Tool.RecordWindow, "窗口录制", Key.F7),
        new(Tool.RecordDisplay, "显示器录制", Key.F8)
    ];
}

internal sealed record Shortcut(ModifierKeys Modifiers, Key Key)
{
    public bool IsValid => Key >= Key.Back && Key < Key.DeadCharProcessed &&
        Key is not (Key.F12 or Key.System or Key.ImeProcessed) &&
        Key is not (>= Key.LeftShift and <= Key.RightAlt) &&
        Key is not (Key.LWin or Key.RWin) &&
        (Modifiers & (ModifierKeys.Control | ModifierKeys.Alt | ModifierKeys.Windows)) != 0 &&
        (Modifiers & ~(ModifierKeys.Control | ModifierKeys.Alt | ModifierKeys.Shift | ModifierKeys.Windows)) == 0;

    public override string ToString()
    {
        var parts = new List<string>(5);
        if (Modifiers.HasFlag(ModifierKeys.Control)) parts.Add("Ctrl");
        if (Modifiers.HasFlag(ModifierKeys.Alt)) parts.Add("Alt");
        if (Modifiers.HasFlag(ModifierKeys.Shift)) parts.Add("Shift");
        if (Modifiers.HasFlag(ModifierKeys.Windows)) parts.Add("Win");
        var name = Key >= Key.D0 && Key <= Key.D9 ? Key.ToString()[1..] : Key.ToString();
        parts.Add(name);
        return string.Join("+", parts);
    }
}

internal static class ShortcutPreferences
{
    private static readonly string SettingsPath = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Pastepin", "shortcuts.json");

    public static Dictionary<Tool, Shortcut?> Defaults() => ToolCommand.All.ToDictionary(
        item => item.Tool, item => (Shortcut?)new Shortcut(ModifierKeys.Control | ModifierKeys.Shift, item.DefaultKey));

    public static Dictionary<Tool, Shortcut?> Load()
    {
        var shortcuts = Defaults();
        if (!File.Exists(SettingsPath))
            return shortcuts;

        var saved = JsonSerializer.Deserialize<Dictionary<Tool, Shortcut?>>(File.ReadAllText(SettingsPath));
        if (saved is null)
            return shortcuts;

        foreach (var command in ToolCommand.All)
        {
            if (saved.TryGetValue(command.Tool, out var shortcut) && (shortcut is null || shortcut.IsValid))
                shortcuts[command.Tool] = shortcut;
        }
        return shortcuts;
    }

    public static void Save(Dictionary<Tool, Shortcut?> shortcuts)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(SettingsPath)!);
        var temporary = SettingsPath + ".tmp";
        try
        {
            File.WriteAllText(temporary, JsonSerializer.Serialize(shortcuts));
            File.Move(temporary, SettingsPath, overwrite: true);
        }
        finally
        {
            File.Delete(temporary);
        }
    }
}

internal sealed class HotkeyListener : IDisposable
{
    private const int HotkeyMessage = 0x0312;
    private const uint NoRepeat = 0x4000;
    private readonly HwndSource window = new(new HwndSourceParameters("Pastepin shortcuts")
    {
        ParentWindow = new IntPtr(-3)
    });
    private readonly HashSet<Tool> registered = [];
    private readonly Action<Tool> onShortcut;

    public HotkeyListener(Action<Tool> onShortcut)
    {
        this.onShortcut = onShortcut;
        window.AddHook(WindowMessage);
    }

    public IReadOnlyList<string> Register(Dictionary<Tool, Shortcut?> shortcuts)
    {
        Clear();
        var conflicts = new List<string>();
        foreach (var command in ToolCommand.All)
        {
            if (shortcuts[command.Tool] is not { } shortcut)
                continue;

            var key = (uint)KeyInterop.VirtualKeyFromKey(shortcut.Key);
            if (key != 0 && RegisterHotKey(window.Handle, Id(command.Tool), (uint)shortcut.Modifiers | NoRepeat, key))
                registered.Add(command.Tool);
            else
                conflicts.Add($"{command.Title}（{shortcut}）");
        }
        return conflicts;
    }

    public void Clear()
    {
        foreach (var tool in registered)
            UnregisterHotKey(window.Handle, Id(tool));
        registered.Clear();
    }

    public void Dispose()
    {
        Clear();
        window.RemoveHook(WindowMessage);
        window.Dispose();
    }

    private static int Id(Tool tool) => (int)tool + 100;

    private IntPtr WindowMessage(IntPtr hwnd, int message, IntPtr wParam, IntPtr lParam, ref bool handled)
    {
        if (message == HotkeyMessage)
        {
            var tool = (Tool)(wParam.ToInt32() - 100);
            if (registered.Contains(tool))
            {
                handled = true;
                window.Dispatcher.BeginInvoke(new Action(() => onShortcut(tool)));
            }
        }
        return IntPtr.Zero;
    }

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool RegisterHotKey(IntPtr hwnd, int id, uint modifiers, uint key);

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool UnregisterHotKey(IntPtr hwnd, int id);
}
