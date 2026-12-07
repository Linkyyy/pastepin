using System.Windows;
using System.Windows.Controls;

namespace Pastepin.Recording;

internal sealed class RecordingSettings : Window
{
    private readonly CheckBox systemAudio = new() { Content = "系统声音", Margin = new Thickness(0, 14, 0, 8) };
    private readonly CheckBox microphone = new() { Content = "麦克风", Margin = new Thickness(0, 0, 0, 16) };

    public RecordingSettings(RecordingTarget target)
    {
        Title = target switch
        {
            RecordingTarget.Region => "区域录制",
            RecordingTarget.Window => "窗口录制",
            _ => "显示器录制",
        };
        WindowStartupLocation = WindowStartupLocation.CenterScreen;
        ResizeMode = ResizeMode.NoResize;
        SizeToContent = SizeToContent.Height;
        Width = 300;

        var stack = new StackPanel { Margin = new Thickness(20) };
        stack.Children.Add(new TextBlock { Text = "录制声音", FontWeight = FontWeights.SemiBold });
        stack.Children.Add(systemAudio);
        stack.Children.Add(microphone);

        var actions = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right };
        var cancel = new Button { Content = "取消", IsCancel = true, Padding = new Thickness(14, 5, 14, 5) };
        var proceed = new Button
        {
            Content = "继续",
            IsDefault = true,
            Padding = new Thickness(14, 5, 14, 5),
            Margin = new Thickness(8, 0, 0, 0),
        };
        proceed.Click += (_, _) => DialogResult = true;
        actions.Children.Add(cancel);
        actions.Children.Add(proceed);
        stack.Children.Add(actions);
        Content = stack;
    }

    public bool SystemAudio => systemAudio.IsChecked == true;

    public bool Microphone => microphone.IsChecked == true;
}
