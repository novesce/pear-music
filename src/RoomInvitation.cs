// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;

namespace PearMusic;

internal static class RoomInvitation
{
    internal static bool CanDraw => File.Exists("/usr/bin/qrencode");

    // Invite keys never go into process arguments, image URLs or temporary files.
    internal static async Task<byte[]> Draw(string text, CancellationToken token)
    {
        _ = new RoomFollow(text);
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(token);
        deadline.CancelAfter(TimeSpan.FromSeconds(3));
        using var child = Process.Start(new ProcessStartInfo("/usr/bin/qrencode")
        {
            UseShellExecute = false, RedirectStandardInput = true, RedirectStandardOutput = true,
            RedirectStandardError = true, ArgumentList = { "-o", "-", "-s", "5", "-l", "M", "-m", "4", "-t", "PNG" }
        }) ?? throw new IOException();
        try
        {
            using var buffer = new MemoryStream();
            var read = child.StandardOutput.BaseStream.CopyToAsync(buffer, deadline.Token);
            await child.StandardInput.BaseStream.WriteAsync(System.Text.Encoding.ASCII.GetBytes(text), deadline.Token);
            child.StandardInput.Close();
            await Task.WhenAll(read, child.WaitForExitAsync(deadline.Token));
            if (child.ExitCode != 0 || buffer.Length is 0 or > 65536) throw new IOException();
            return buffer.ToArray();
        }
        finally { if (!child.HasExited) child.Kill(); }
    }
}
