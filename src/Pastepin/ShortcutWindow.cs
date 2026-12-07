using System;
using System.Collections.Generic;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;

namespace Pastepin;

internal sealed class ShortcutWindow : Window
{
    private readonly Dictionary<Tool, Shortcut?> shortcuts;
    private readonly TextBlock feedback = new()
    {
        Margin = new Thickness(0, 10, 0, 0),
        Foreground = System.Windows.Media.Brushes.DarkRed,
        TextWrapping = TextWrapping.Wrap,
        MaxWidth = 490
    };

    public ShortcutWindow(Dictionary<Tool, Shortcut?> current,
        Func<Dictionary<Tool, Shortcut?>, string?> save)
    {
        shortcuts = new(current);
        Title = "Pastepin 快捷键";
        FontFamily = new System.Windows.Media.FontFamily("Segoe UI, Microsoft YaHei UI");
        FontSize = 14;
        SizeToContent = SizeToContent.WidthAndHeight;
        ResizeMode = ResizeMode.NoResize;
        WindowStartupLocation = WindowStartupLocation.CenterScreen;
        var content = new StackPanel { Margin = new Thickness(22) };
        Content = content;
        content.Children.Add(new TextBlock
        {
            Text = "选中输入框后按下组合键，按 Delete 清除。",
            Margin = new Thickness(0, 0, 0, 12)
        });

        foreach (var command in ToolCommand.All)
        {
            var row = new DockPanel { Margin = new Thickness(0, 3, 0, 3) };
            var input = new TextBox { Width = 165, IsReadOnly = true, Padding = new Thickness(6, 4, 6, 4) };
            var label = new Label { Width = 140, Content = command.Title, Target = input };
            System.Windows.Automation.AutomationProperties.SetName(input, command.Title);
            row.Children.Add(label);
            row.Children.Add(input);
            content.Children.Add(row);
            input.Text = shortcuts[command.Tool]?.ToString() ?? "未设置";
            input.PreviewKeyDown += (_, e) => ReadShortcut(command.Tool, input, e);
        }

        content.Children.Add(feedback);
        var actions = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = HorizontalAlignment.Right,
            Margin = new Thickness(0, 12, 0, 0)
        };
        content.Children.Add(actions);
        var cancel = new Button { Content = "取消", IsCancel = true, MinWidth = 80, Margin = new Thickness(0, 0, 8, 0) };
        var confirm = new Button { Content = "保存", IsDefault = true, MinWidth = 80 };
        actions.Children.Add(cancel);
        actions.Children.Add(confirm);
        confirm.Click += (_, _) =>
        {
            feedback.Text = save(shortcuts) ?? "";
            if (feedback.Text.Length == 0)
                DialogResult = true;
        };
    }

    private void ReadShortcut(Tool tool, TextBox input, KeyEventArgs e)
    {
        var key = e.Key == Key.System ? e.SystemKey : e.Key;
        var modifiers = Keyboard.Modifiers;
        if (modifiers == ModifierKeys.None && key is (Key.Tab or Key.Escape or Key.Enter))
            return;

        e.Handled = true;
        if (modifiers == ModifierKeys.None && key is (Key.Delete or Key.Back))
        {
            shortcuts[tool] = null;
            input.Text = "未设置";
            feedback.Text = "";
            return;
        }
        if (key is (>= Key.LeftShift and <= Key.RightAlt) or Key.LWin or Key.RWin)
            return;

        var shortcut = new Shortcut(modifiers, key);
        if (shortcut.IsValid)
        {
            shortcuts[tool] = shortcut;
            input.Text = shortcut.ToString();
            feedback.Text = "";
        }
        else
        {
            feedback.Text = "请使用包含 Ctrl、Alt 或 Win 的组合键。F12 由 Windows 保留。";
        }
    }
}
