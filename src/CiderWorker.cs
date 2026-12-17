// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace PearMusic;

// An optional WebKit process per active plugin. Never load third-party code
// into either the Avalonia app or the signed-in Firefox player.
internal static class CiderWorker
{
    internal static ProcessStartInfo StartInfo(string display, string? auth)
    {
        if (!Regex.IsMatch(display, @"^:[0-9]{1,5}(\.0)?$")) throw new InvalidOperationException("A local X11 display is required.");
        var socket = "/tmp/.X11-unix/X" + display[1..].Split('.')[0];
        var dir = Path.TrimEndingDirectorySeparator(AppContext.BaseDirectory);
        var start = new ProcessStartInfo("/usr/bin/bwrap")
        {
            RedirectStandardInput = true, RedirectStandardOutput = true,
            RedirectStandardError = true, UseShellExecute = false
        };
        start.Environment.Clear();
        void Add(params string[] values) { foreach (var arg in values) start.ArgumentList.Add(arg); }
        void Env(string key, string value) => Add("--setenv", key, value);
        Add("--unshare-all", "--die-with-parent", "--new-session", "--cap-drop", "ALL", "--clearenv",
            "--ro-bind", "/usr", "/usr", "--symlink", "usr/lib", "/lib", "--symlink", "usr/lib64", "/lib64",
            "--symlink", "usr/bin", "/bin", "--proc", "/proc", "--dev", "/dev", "--tmpfs", "/tmp",
            "--dir", "/tmp/home", "--dir", "/tmp/run", "--dir", "/tmp/.X11-unix", "--ro-bind", socket, socket,
            "--ro-bind", dir, "/app", "--chdir", "/app");
        foreach (var path in new[] { "/etc/fonts", "/etc/ld.so.cache", "/var/cache/fontconfig", "/etc/localtime" })
            Add("--ro-bind-try", path, path);
        foreach (string folder in new[] { "block", "bus", "class", "dev", "devices", "firmware", "fs", "kernel", "module" }) Add("--dir", "/sys/" + folder);
        if (auth != null && File.Exists(auth))
        {
            Add("--ro-bind", auth, "/tmp/authority");
            Env("XAUTHORITY", "/tmp/authority");
        }
        Env("DISPLAY", display);
        Env("PATH", "/usr/bin");
        Env("HOME", "/tmp/home");
        Env("XDG_RUNTIME_DIR", "/tmp/run");
        Env("LANG", "C.UTF-8");
        Env("GDK_BACKEND", "x11");
        Env("GSK_RENDERER", "cairo");
        Env("GTK_A11Y", "none");
        Env("GIO_USE_VFS", "local");
        Env("LIBGL_ALWAYS_SOFTWARE", "1");
        Env("DOTNET_EnableDiagnostics", "0");
        Env("PEAR_PLUGIN_PROCESS", "1");
        if (!File.Exists(Path.Combine(dir, "libcoreclr.so")))
        {
            var root = Path.GetFullPath(Path.Combine(RuntimeEnvironment.GetRuntimeDirectory(), "../../.."));
            foreach (string part in new[] { "host/fxr", "shared/Microsoft.NETCore.App" })
                Add("--ro-bind", Path.Combine(root, part), "/runtime/" + part);
            Env("DOTNET_ROOT", "/runtime");
        }
        Add("--", "/app/pear-music", "--cider-worker");
        return start;
    }

    private const string Gtk = "libgtk-4.so.1", WebKit = "libwebkitgtk-6.0.so.4", Core = "libjavascriptcoregtk-6.0.so.1";
    [DllImport(Gtk)] private static extern int gtk_init_check();
    [DllImport(Gtk)] private static extern nint gtk_window_new();
    [DllImport(Gtk)] private static extern void gtk_window_set_title(nint window, string title);
    [DllImport(Gtk)] private static extern void gtk_window_set_hide_on_close(nint window, int hide);
    [DllImport(Gtk)] private static extern void gtk_window_set_default_size(nint window, int width, int height);
    [DllImport(Gtk)] private static extern void gtk_window_set_child(nint window, nint widget);
    [DllImport(Gtk)] private static extern void gtk_window_minimize(nint window);
    [DllImport(Gtk)] private static extern int gtk_window_is_maximized(nint window);
    [DllImport(Gtk)] private static extern void gtk_window_maximize(nint window);
    [DllImport(Gtk)] private static extern void gtk_window_unmaximize(nint window);
    [DllImport(Gtk)] private static extern void gtk_widget_set_visible(nint widget, int visible);
    [DllImport(Gtk)] private static extern void gtk_window_present(nint window);
    [DllImport("libglib-2.0.so.0")] private static extern int g_main_context_iteration(nint context, int block);
    [DllImport("libglib-2.0.so.0")] private static extern void g_free(nint data);
    [DllImport("libgobject-2.0.so.0")] private static extern ulong g_signal_connect_data(
        nint obj, string signal, nint callback, nint data, nint destroy, int flags);
    [DllImport(WebKit)] private static extern nint webkit_web_view_new();
    [DllImport(WebKit)] private static extern nint webkit_web_view_get_settings(nint view);
    [DllImport(WebKit)] private static extern void webkit_settings_set_enable_media_stream(nint settings, int enabled);
    [DllImport(WebKit)] private static extern void webkit_settings_set_enable_webrtc(nint settings, int enabled);
    [DllImport(WebKit)] private static extern void webkit_settings_set_javascript_can_access_clipboard(nint settings, int enabled);
    [DllImport(WebKit)] private static extern void webkit_settings_set_javascript_can_open_windows_automatically(nint settings, int enabled);
    [DllImport(WebKit)] private static extern nint webkit_web_view_get_user_content_manager(nint view);
    [DllImport(WebKit)] private static extern int webkit_user_content_manager_register_script_message_handler(nint manager, string name, nint world);
    [DllImport(WebKit)] private static extern void webkit_web_view_load_html(nint view, string text, string baseUri);
    [DllImport(WebKit)] private static extern void webkit_web_view_evaluate_javascript(nint view, string text, nint length,
        nint world, nint uri, nint cancellable, nint callback, nint data);
    [DllImport(WebKit)] private static extern void webkit_permission_request_deny(nint request);
    [DllImport(WebKit)] private static extern void webkit_file_chooser_request_cancel(nint request);
    [DllImport(Core)] private static extern nint jsc_value_to_string(nint value);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] private delegate void Message(nint sender, nint result, nint data);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)] private delegate int Filter(nint sender, nint request, nint data);
    private static readonly Message Receive = OnMessage;
    private static readonly Filter Deny = (_, request, _) => { webkit_permission_request_deny(request); return 1; };
    private static readonly Filter NoFiles = (_, request, _) => { webkit_file_chooser_request_cancel(request); return 1; };
    private static readonly Filter NoMenu = (_, _, _) => 1;
    private static readonly string Channel = Convert.ToHexString(RandomNumberGenerator.GetBytes(24));
    private static bool loaded;

    private static void OnMessage(nint sender, nint result, nint data)
    {
        var ptr = jsc_value_to_string(result);
        try
        {
            var raw = Marshal.PtrToStringUTF8(ptr);
            if (raw == null || !raw.StartsWith(Channel, StringComparison.Ordinal) || raw.Length > 65536) return;
            var line = raw[Channel.Length..];
            if (line == "loaded") loaded = true;
            else if (line.Length > 0 && !line.Contains('\n') && !line.Contains('\r')) Console.WriteLine(line);
        }
        catch (IOException) { Environment.Exit(0); }
        finally { g_free(ptr); }
    }

    internal static string Page(string script)
    {
        // The outer document owns the native channel. The guest has an opaque
        // origin, no forms, top-level navigation, popups or storage access.
        var frame = """
            <!doctype html><meta charset=utf-8><style>html{color-scheme:dark;font:16px system-ui;color:#f5edf4;background:#151318}body{margin:20px}button{padding:8px 14px;background:#3b2c3d;color:inherit;border:0;border-radius:6px;cursor:pointer}</style>
            <body><script>addEventListener('message',function boot(e){
              if(e.source!==parent||e.data?.type!=='init')return;
              removeEventListener('message',boot);
              window.pear=e.data.pear;
            """ + "\n" + script + "\n});</script>";
        return $$"""
            <!doctype html><meta charset=utf-8>
            <meta http-equiv="Content-Security-Policy" content="default-src 'none'; script-src 'unsafe-inline' blob: data:; style-src 'unsafe-inline' data:; img-src data: blob:; font-src data:; frame-src 'self' about:; connect-src 'none'; base-uri 'none'; form-action 'none'">
            <style>*{margin:0;border:0}body{background:#151318}iframe{height:100vh;width:100vw;display:block}</style>
            <iframe sandbox="allow-scripts" referrerpolicy="no-referrer"></iframe>
            <script>(()=>{
              const frame=document.querySelector('iframe'), post=s=>webkit.messageHandlers.pear.postMessage('{{Channel}}'+s);
              window.deliver=data=>data.type==='ping'?post('pong'):frame.contentWindow.postMessage(data,'*');
              frame.onload=()=>post('loaded');
              addEventListener('message',e=>{
                if(e.source!==frame.contentWindow||!e.data||typeof e.data!=='object')return;
                const line=JSON.stringify(e.data);
                if(line.length<65000)post(line);
              });
              frame.srcdoc={{JsonSerializer.Serialize(frame)}};
            })()</script>
            """;
    }

    internal static int MainLoop()
    {
        if (Environment.GetEnvironmentVariable("PEAR_PLUGIN_PROCESS") != "1") return 1;
        try
        {
            if (gtk_init_check() == 0) return 2;
            nint window = gtk_window_new(), view = webkit_web_view_new();
            gtk_window_set_default_size(window, 780, 610);
            gtk_window_set_hide_on_close(window, 1);
            gtk_window_set_title(window, "Pear Music · Cider plugin");
            gtk_window_set_child(window, view);
            var settings = webkit_web_view_get_settings(view);
            webkit_settings_set_enable_media_stream(settings, 0);
            webkit_settings_set_enable_webrtc(settings, 0);
            webkit_settings_set_javascript_can_access_clipboard(settings, 0);
            webkit_settings_set_javascript_can_open_windows_automatically(settings, 0);
            var manager = webkit_web_view_get_user_content_manager(view);
            static void Signal(nint obj, string signal, Delegate handler) =>
                g_signal_connect_data(obj, signal, Marshal.GetFunctionPointerForDelegate(handler), 0, 0, 0);
            Signal(manager, "script-message-received::pear", Receive);
            Signal(view, "permission-request", Deny);
            Signal(view, "run-file-chooser", NoFiles);
            Signal(view, "context-menu", NoMenu);
            if (webkit_user_content_manager_register_script_message_handler(manager, "pear", 0) == 0) return 3;
            using var stream = typeof(CiderWorker).Assembly.GetManifestResourceStream("PearMusic.src.Cider.host.js")!;
            using var reader = new StreamReader(stream);
            webkit_web_view_load_html(view, Page(reader.ReadToEnd()), "https://pear.invalid/");
            var next = Task.Run(Console.ReadLine);
            while (true)
            {
                for (int i = 0; i < 64 && g_main_context_iteration(0, 0) != 0; i++) { }
                if (loaded && next.IsCompleted)
                {
                    if (next.Result is not { } line) return 0;
                    if (line == "show") gtk_window_present(window);
                    else if (line == "hide") gtk_widget_set_visible(window, 0);
                    else if (line == "minimize") gtk_window_minimize(window);
                    else if (line == "maximize")
                    {
                        if (gtk_window_is_maximized(window) != 0) gtk_window_unmaximize(window);
                        else gtk_window_maximize(window);
                    }
                    else webkit_web_view_evaluate_javascript(view, "window.deliver(JSON.parse(" + JsonSerializer.Serialize(line) + "))", -1, 0, 0, 0, 0, 0);
                    next = Task.Run(Console.ReadLine);
                }
                else Thread.Sleep(16);
            }
        }
        catch (Exception e) when (e is DllNotFoundException or EntryPointNotFoundException) { return 4; }
        catch (Exception) { return 5; }
    }
}
