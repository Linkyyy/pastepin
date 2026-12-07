using System;
using System.IO;
using System.Windows;
using System.Windows.Media.Imaging;
using Microsoft.Win32;

namespace Pastepin.Editor;

public static class ImageFile
{
    public static string? Save(Window owner, BitmapSource image, bool pngOnly = false)
    {
        var dialog = new SaveFileDialog
        {
            Title = "保存截图",
            Filter = pngOnly
                ? "PNG 图像 (*.png)|*.png"
                : "PNG 图像 (*.png)|*.png|JPEG 图像 (*.jpg;*.jpeg)|*.jpg;*.jpeg",
            FileName = $"Pastepin-{DateTime.Now:yyyyMMdd-HHmmss}",
            AddExtension = true,
            OverwritePrompt = true,
            CheckPathExists = true
        };

        if (dialog.ShowDialog(owner) != true)
            return null;

        string path = dialog.FileName;
        BitmapEncoder encoder = Path.GetExtension(path).ToLowerInvariant() switch
        {
            ".png" => new PngBitmapEncoder(),
            ".jpg" or ".jpeg" when !pngOnly => new JpegBitmapEncoder { QualityLevel = 95 },
            _ => throw new InvalidOperationException(pngOnly
                ? "请选择 PNG 文件扩展名。"
                : "请选择 PNG、JPG 或 JPEG 文件扩展名。")
        };

        string directory = Path.GetDirectoryName(path)
            ?? throw new IOException("无法确定图片的保存目录。");
        string temporaryPath = Path.Combine(directory, $".pastepin-{Guid.NewGuid():N}.tmp");
        encoder.Frames.Add(BitmapFrame.Create(image));
        var stream = new FileStream(temporaryPath, FileMode.CreateNew, FileAccess.Write);
        try
        {
            using (stream)
                encoder.Save(stream);
            File.Move(temporaryPath, path, overwrite: true);
            return path;
        }
        catch
        {
            try { File.Delete(temporaryPath); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
            throw;
        }
    }
}
