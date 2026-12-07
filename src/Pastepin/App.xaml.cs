using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Media.Imaging;
using Pastepin.Capture;
using Pastepin.Editor;
using Pastepin.Recording;
using Pastepin.Scrolling;
using Forms = System.Windows.Forms;

namespace Pastepin;

public partial class App : Application
{
    private Dictionary<Tool, Shortcut?> shortcuts = ShortcutPreferences.Defaults();
    private HotkeyListener? hotkeys;
    private Mutex? instanceMutex;
    private Forms.NotifyIcon? tray;
    private Forms.ContextMenuStrip? menu;
    private System.Drawing.Icon? icon;
    private ScrollCapture? scrollWindow;
    private bool choosing;
    private bool exiting;

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        var mutex = new Mutex(true, @"Local\Pastepin.Tray", out bool firstInstance);
        if (!firstInstance)
        {
            mutex.Dispose();
            MessageBox.Show("Pastepin 已在系统托盘运行。", "Pastepin");
            Shutdown();
            return;
        }
        instanceMutex = mutex;
        string? settingsError = null;
        try
        {
            shortcuts = ShortcutPreferences.Load();
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or System.Text.Json.JsonException)
        {
            settingsError = $"读取快捷键设置失败，已使用默认配置。{error.Message}";
        }

        hotkeys = new HotkeyListener(tool => _ = RunToolAsync(tool));
        using (var stream = typeof(App).Assembly.GetManifestResourceStream("Pastepin.ico")!)
        using (var embedded = new System.Drawing.Icon(stream))
            icon = (System.Drawing.Icon)embedded.Clone();

        tray = new Forms.NotifyIcon { Text = "Pastepin", Icon = icon, Visible = true };
        tray.DoubleClick += (_, _) => _ = RunToolAsync(Tool.Region);
        tray.BalloonTipClicked += (_, _) => Dispatcher.BeginInvoke(new Action(EditShortcuts));
        RefreshMenu();
        var conflicts = hotkeys.Register(shortcuts);
        if (settingsError is not null)
            Notify(settingsError);
        if (conflicts.Count != 0)
            Notify($"有快捷键被占用，可在托盘菜单中修改。{string.Join("、", conflicts)}");
    }

    protected override void OnExit(ExitEventArgs e)
    {
        hotkeys?.Dispose();
        if (tray is not null)
        {
            tray.Visible = false;
            tray.Dispose();
        }
        menu?.Dispose();
        icon?.Dispose();
        instanceMutex?.ReleaseMutex();
        instanceMutex?.Dispose();
        base.OnExit(e);
    }

    private void RefreshMenu()
    {
        var previousMenu = menu;
        menu = new Forms.ContextMenuStrip();
        foreach (var command in ToolCommand.All)
        {
            if (command.Tool is Tool.Color or Tool.RecordRegion)
                menu.Items.Add(new Forms.ToolStripSeparator());
            var item = new Forms.ToolStripMenuItem(command.Title)
            {
                ShortcutKeyDisplayString = shortcuts[command.Tool]?.ToString() ?? ""
            };
            item.Click += (_, _) => _ = RunToolAsync(command.Tool);
            menu.Items.Add(item);
        }
        menu.Items.Add(new Forms.ToolStripSeparator());
        menu.Items.Add("快捷键设置…", null, (_, _) => EditShortcuts());
        menu.Items.Add("退出 Pastepin", null, async (_, _) => await QuitAsync());
        tray!.ContextMenuStrip = menu;
        previousMenu?.Dispose();
    }

    private async Task RunToolAsync(Tool tool)
    {
        if (choosing || exiting)
            return;

        choosing = true;
        try
        {
            BitmapSource? screenshot = null;
            switch (tool)
            {
                case Tool.Region:
                    if (await SelectionOverlay.SelectAsync() is { } region)
                        screenshot = ScreenCapture.Capture(region);
                    break;
                case Tool.Window:
                    if (await SelectionOverlay.SelectWindowAsync() is { } hwnd)
                        screenshot = await Task.Run(() => ScreenCapture.CaptureWindow(hwnd));
                    break;
                case Tool.Display:
                    // Let the tray menu disappear before reading the screen.
                    await System.Windows.Threading.Dispatcher.Yield(System.Windows.Threading.DispatcherPriority.ApplicationIdle);
                    screenshot = ScreenCapture.Capture(ScreenCapture.DisplayAtCursor());
                    break;
                case Tool.Color:
                    await PixelPicker.PickAsync();
                    break;
                case Tool.Scroll:
                    if (scrollWindow is not null)
                    {
                        scrollWindow.Activate();
                    }
                    else if (await SelectionOverlay.SelectAsync() is { } scrollRegion)
                    {
                        scrollWindow = new ScrollCapture(scrollRegion);
                        scrollWindow.Closed += (_, _) => scrollWindow = null;
                        scrollWindow.Show();
                    }
                    break;
                case Tool.RecordRegion:
                    await RecorderWorkflow.StartAsync(RecordingTarget.Region);
                    break;
                case Tool.RecordWindow:
                    await RecorderWorkflow.StartAsync(RecordingTarget.Window);
                    break;
                case Tool.RecordDisplay:
                    await RecorderWorkflow.StartAsync(RecordingTarget.Display);
                    break;
            }

            if (screenshot is not null)
                new ScreenshotEditor(screenshot).Show();
        }
        catch (Exception error)
        {
            if (!exiting)
                MessageBox.Show(error.Message, "Pastepin", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
        finally
        {
            choosing = false;
        }
    }

    private void EditShortcuts()
    {
        if (choosing || exiting)
            return;

        choosing = true;
        hotkeys!.Clear();
        try
        {
            var window = new ShortcutWindow(shortcuts, SaveShortcuts);
            if (window.ShowDialog() == true)
                RefreshMenu();
        }
        finally
        {
            hotkeys.Register(shortcuts);
            choosing = false;
        }
    }

    private string? SaveShortcuts(Dictionary<Tool, Shortcut?> candidate)
    {
        var conflicts = hotkeys!.Register(candidate);
        if (conflicts.Count != 0)
        {
            hotkeys.Clear();
            return $"快捷键冲突。请修改 {string.Join("、", conflicts)}。";
        }

        try
        {
            ShortcutPreferences.Save(candidate);
            shortcuts = candidate;
            return null;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            hotkeys.Clear();
            return $"保存快捷键失败。{error.Message}";
        }
    }

    private void Notify(string message) => tray?.ShowBalloonTip(5000, "Pastepin", message, Forms.ToolTipIcon.Info);

    private async Task QuitAsync()
    {
        if (exiting)
            return;

        exiting = true;
        try
        {
            await RecorderWorkflow.StopAsync();
        }
        catch (Exception error)
        {
            MessageBox.Show(error.Message, "Pastepin", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
        finally
        {
            Shutdown();
        }
    }
}
