using System;
using System.Runtime.InteropServices;
using System.Threading.Tasks;

namespace Pastepin.Editor;

public static class ClipboardRetry
{
    public static async Task<bool> TryAsync(Action operation)
    {
        const int attempts = 4;
        for (int attempt = 1; ; attempt++)
        {
            try
            {
                operation();
                return true;
            }
            catch (ExternalException)
            {
                if (attempt == attempts)
                    return false;
                await Task.Delay(40);
            }
        }
    }
}
