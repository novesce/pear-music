// SPDX-License-Identifier: GPL-3.0-only
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using Avalonia.Platform.Storage;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private void OpenApiSetup()
    {
        var stop = new CancellationTokenSource();
        var token = stop.Token;
        bool saved = AppleCredentials.Saved, available = AppleCredentials.Available;
        var status = PageNote("", Accent, 13);
        var form = Col(12);
        var developer = Secret("Developer token");
        var user = Secret("Music User Token");
        var team = IdField("Team ID");
        var signingTeam = IdField("Team ID");
        var key = IdField("Key ID");
        var picker = Txt("No key selected", 14, "#c6c2cf");
        var expiry = PageNote("", Accent, 13);
        CancellationTokenSource? consent = null;
        var cancelConsent = Btn("Cancel authorization", CancelConsent);
        cancelConsent.IsVisible = false;
        string selected = "", lastSuggestion = "";
        string? authorizedDeveloper = null;
        var load = Btn("Load saved", () => Connect(loadSaved: true));
        load.IsVisible = saved && available;
        var forget = Btn("Forget", Forget);
        forget.IsVisible = directApi != null || saved;
        var save = Btn("Check and save", () => Connect(save: true), primary: true);
        save.IsVisible = available;
        var once = Btn("Use once", () => Connect(), primary: !available);

        var section = new Border();
        var scroll = new ScrollViewer();
        var pages = new Control[4];
        var steps = new UniformGrid { Columns = 4, Rows = 1 };
        var stepNames = new[] { "Account", "Media ID", "Private key", "Connect" };
        for (int i = 0; i < stepNames.Length; i++)
        {
            int target = i;
            var tab = Btn("", () => ShowStep(target));
            tab.HorizontalAlignment = HorizontalAlignment.Stretch;
            tab.Padding = new(3);
            tab.CornerRadius = new(0);
            tab.BorderThickness = new(0, 0, 0, 2);
            AutomationProperties.SetName(tab, "Step " + (i + 1) + " · " + stepNames[i]);
            steps.Children.Add(tab);
        }

        var accountPage = Col(13,
            Txt("Use your Apple Music sign-in", 21, bold: true),
            PageNote("Pear automatically uses Firefox for your library, favorites and playlists without API keys. Use the same Apple Music sign-in as playback."),
            Row(7, Btn("Use Firefox", UseFirefox, "music", true),
                Btn("Skip setup", CloseDialog)),
            Card(Col(9, Caption("Optional · Direct API access", Accent),
                PageNote("Create keys as an Account Holder or Admin in the Apple Developer Program. Membership usually costs US$99 per year, separate from your music subscription."),
                Row(6, Link("Developer account", "account/"), Link("Enrollment details", "programs/enroll/")),
                PageNote("In your Apple Developer account, open Membership details. Copy your 10-character Team ID here.", size: 13),
                team), padding: 15),
            Line("*,Auto", Btn("I have a developer token", () => ShowStep(3)), Btn("Next", () => ShowStep(1), "right", true)));

        var mediaPage = Col(13,
            Txt("Register a Media ID", 21, bold: true),
            PageNote("Reuse a MusicKit-enabled Media ID if you have one. Otherwise, open Certificates, Identifiers & Profiles in your developer account."),
            Row(6, Link("Open Identifiers", "account/resources/identifiers/list"),
                Link("Apple’s guide", "help/account/capabilities/create-a-media-identifier-and-private-key/")),
            Card(Col(12,
                Step("1", "Under Identifiers, choose +, select Media IDs, then continue."),
                Step("2", "Name the app Pear Music. You’ll see that description when you authorize library access."),
                Step("3", "Enter a unique reverse-domain identifier, such as com.yourdomain.pear. Enable MusicKit and register the identifier.")
            ), padding: 16),
            PageNote("The Media ID identifies the app. Keep the Team ID from Membership details for signing.", size: 13),
            Foot(0, "Next", () => ShowStep(2)));

        var privatePage = Col(12,
            Txt("Create a Media Services key", 21, bold: true),
            PageNote("Under Keys, choose +, name the key and enable Media Services. Use Configure to select your MusicKit Media ID. Register the key and copy its Key ID."),
            Row(6, Link("Open Keys", "account/resources/authkeys/list"),
                Link("Key instructions", "help/account/keys/create-a-private-key/")),
            Card(Col(9,
                PageNote("Download the .p8 file once and keep it safe. Pear signs on this PC. The private key stays in its original file.", size: 13),
                Line("Auto,*", Btn("Choose .p8 key", ChooseKey, "open"), picker),
                Line("*,*", Col(4, Txt("Team ID", bold: true), signingTeam), Col(4, Txt("Key ID", bold: true), key))
            ), padding: 15),
            PageNote("You can find the Key ID on Apple’s key details page. Check any ID suggested from the filename.", size: 13),
            Foot(1, "Generate 30-day token", Generate));

        var manual = Btn("Paste a Music User Token", () =>
        {
            user.IsVisible = true;
            user.Focus();
        });
        user.IsVisible = false;
        string keyring = !available
            ? "Install secret-tool and enable a desktop keyring to save. Use once lasts until you quit."
            : saved ? "Use once keeps your saved connection unchanged. Saving replaces it in your desktop keyring."
            : "Use once lasts until you quit. Check and save stores both tokens in your desktop keyring.";
        var connectPage = Col(10,
            Line("*,Auto", Txt("Connect Apple Music", 21, bold: true), Btn("Use a .p8 key", () => ShowStep(2))),
            Txt("Developer token", bold: true), developer, expiry,
            Card(Col(8, Caption("Library access  ·  optional", Accent),
                PageNote("Authorize this app through Apple in your browser to browse your library and edit favorites and playlists. For catalog access only, skip this step.", size: 13),
                Row(4, Btn("Authorize with Apple", Authorize, "user", true), manual),
                user), padding: 14),
            PageNote("Enter passwords and verification codes only on Apple’s sign-in page. " + keyring, size: 13),
            Line("*,Auto", Row(4, Btn("Back", () => ShowStep(2), "left"), Btn("Use Firefox", UseFirefox)), Row(4, once, save)));
        pages = [accountPage, mediaPage, privatePage, connectPage];
        var header = Line("*,Auto", DisplayText("Apple Music API", 30), Btn("", CloseDialog, "close", hint: "Close"));
        var state = Line("*,Auto", Caption(directApi?.Personal == true ? "Library API connected" : directApi != null ? "Catalog API connected" :
            saved ? "Saved API available" : "Guided setup", Accent), Row(4, load, forget));
        form.Children.AddRange([state, steps, section]);
        var body = Col(11, header, form, status, cancelConsent);
        scroll.Content = body;
        body.DetachedFromVisualTree += (_, _) =>
        {
            stop.Cancel();
            developer.Clear();
            user.Clear();
            selected = "";
            stop.Dispose();
        };
        developer.TextChanged += (_, _) =>
        {
            var value = developer.Text?.Trim() ?? "";
            if (authorizedDeveloper != null && value != authorizedDeveloper)
            {
                authorizedDeveloper = null;
                user.Clear();
                status.Text = "Developer token changed. Authorize again for library access.";
            }
            expiry.Text = AppleCredentials.Expiry(value) is { } date
                ? $"Token expiry · {date.LocalDateTime:g}  ·  Apple verifies the token when you connect."
                : "Paste your developer token or generate one in the Private key step.";
        };
        expiry.Text = "Paste your developer token or generate one in the Private key step.";
        ShowStep(directApi != null ? 3 : 0);
        Dialog(scroll, 620);

        void ShowStep(int current)
        {
            if (section.Child == pages[0]) signingTeam.Text = team.Text;
            if (section.Child == pages[2]) team.Text = signingTeam.Text;
            for (int i = 0; i < steps.Children.Count; i++)
            {
                bool active = i == current;
                var button = (Button)steps.Children[i];
                var color = active ? Accent : "#bdb9c6";
                button.Content = Txt((i + 1) + "  " + stepNames[i], 14, color, active);
                button.BorderBrush = Ink(active ? Accent : "#45414b");
            }
            section.Child = pages[current];
            status.Text = "";
            scroll.Offset = default;
        }

        Control Step(string number, string text) => Line("Auto,*",
            Txt(number, 18, Accent, true), PageNote(text, "#ebe7ee"));
        Control Foot(int back, string title, Action next) => Line("*,Auto",
            Btn("Back", () => ShowStep(back), "left"), Btn(title, next, "right", true));

        Button Link(string label, string path) => Btn(label, () => OpenApplePage(path), "link");
        async void OpenApplePage(string path)
        {
            var address = new Uri("https://developer.apple.com/" + path);
            try { if (await Launcher.LaunchUriAsync(address)) return; }
            catch (Exception) { }
            if (!token.IsCancellationRequested) status.Text = "Open " + address + " in your browser.";
        }

        TextBox IdField(string title)
        {
            var field = Input(title);
            field.MaxLength = 32;
            AutomationProperties.SetName(field, title);
            return field;
        }

        TextBox Secret(string title)
        {
            var field = Input("Paste token");
            field.PasswordChar = '●';
            field.IsUndoEnabled = false;
            field.MaxLength = AppleCredentials.MaxLength;
            AutomationProperties.SetName(field, title);
            return field;
        }

        async void ChooseKey()
        {
            form.IsEnabled = false;
            try
            {
                var files = await StorageProvider.OpenFilePickerAsync(new FilePickerOpenOptions
                {
                    Title = "Choose your MusicKit private key", AllowMultiple = false,
                    FileTypeFilter = [new FilePickerFileType("Media Services key") { Patterns = ["*.p8", "*.P8"] }]
                });
                if (files.Count == 0 || token.IsCancellationRequested) return;
                using var file = files[0];
                selected = file.TryGetLocalPath() ?? throw new IOException();
                picker.Text = file.Name;
                var suggestion = AppleCredentials.SuggestedKeyId(file.Name);
                if (string.IsNullOrWhiteSpace(key.Text) || key.Text == lastSuggestion)
                    key.Text = suggestion;
                lastSuggestion = suggestion;
                status.Text = suggestion == "" ? "Enter the Key ID shown in Apple Developer." :
                    key.Text == suggestion ? "Confirm the suggested Key ID before signing." :
                    "The filename suggests Key ID " + suggestion + ". Check your entry before signing.";
            }
            catch (Exception) { status.Text = "Choose a local .p8 file."; }
            finally { form.IsEnabled = true; }
        }

        async void Generate()
        {
            var teamId = signingTeam.Text?.Trim().ToUpperInvariant() ?? "";
            var keyId = key.Text?.Trim().ToUpperInvariant() ?? "";
            if (teamId.Length != 10 || keyId.Length != 10)
            {
                status.Text = "Enter both 10-character IDs. Team ID is under Membership details. Key ID is under Keys.";
                return;
            }
            if (selected.Length == 0) { status.Text = "Choose your Media Services .p8 file first."; return; }
            form.IsEnabled = false;
            try
            {
                var value = await AppleCredentials.SignAsync(teamId, keyId, selected, token);
                if (token.IsCancellationRequested) return;
                authorizedDeveloper = null;
                developer.Text = value;
                user.Clear();
                ShowStep(3);
                status.Text = "Developer token ready. Choose Authorize with Apple for library access.";
            }
            catch (Exception) { status.Text = "Check both IDs and choose a local MusicKit .p8 private key."; }
            finally { form.IsEnabled = true; }
        }

        void CancelConsent() => consent?.Cancel();
        async void Authorize()
        {
            var dev = developer.Text?.Trim() ?? "";
            if (dev.Length == 0) { status.Text = "Enter or generate your developer token first."; developer.Focus(); return; }
            using var request = CancellationTokenSource.CreateLinkedTokenSource(token);
            consent = request;
            cancelConsent.IsVisible = true;
            form.IsEnabled = false;
            try
            {
                status.Text = "Checking the developer token with Apple…";
                await new AppleApi(dev, "").ValidateAsync(Market, request.Token);
                request.Token.ThrowIfCancellationRequested();
                status.Text = "Approve access on Apple’s page in your browser. Keep Pear open.";
                string result = await AppleConsent.AuthorizeAsync(dev, uri => Launcher.LaunchUriAsync(uri), request.Token);
                request.Token.ThrowIfCancellationRequested();
                await new AppleApi(dev, result).ValidateAsync(Market, request.Token);
                request.Token.ThrowIfCancellationRequested();
                authorizedDeveloper = dev;
                user.Text = result;
                user.IsVisible = true;
                status.Text = "Library authorized. Choose Use once or Check and save to finish.";
                Activate();
            }
            catch (OperationCanceledException) { status.Text = "Authorization canceled. You can try again."; }
            catch (IOException e) { status.Text = e.Message; }
            catch (Exception) { status.Text = "Couldn’t complete authorization. Check your token and browser’s popup settings."; }
            finally
            {
                consent = null;
                form.IsEnabled = true;
                cancelConsent.IsVisible = false;
            }
        }
        async void Connect(bool loadSaved = false, bool save = false)
        {
            var dev = developer.Text?.Trim() ?? "";
            var personal = user.Text?.Trim() ?? "";
            if (!loadSaved && dev.Length == 0)
            {
                status.Text = "Paste a developer token or generate one with your .p8 key.";
                developer.Focus();
                return;
            }
            form.IsEnabled = false;
            status.Text = "Checking your connection…";
            try
            {
                AppleApi api;
                try
                {
                    api = loadSaved ? await AppleCredentials.UnlockAsync(token) : new AppleApi(dev, personal);
                }
                catch (Exception)
                {
                    status.Text = loadSaved ? "Unlock your desktop keyring and try again." : "Check the format of both tokens.";
                    return;
                }
                token.ThrowIfCancellationRequested();
                try { await api.ValidateAsync(Market, token); }
                catch (IOException e) { status.Text = e.Message; return; }
                token.ThrowIfCancellationRequested();
                if (save)
                {
                    status.Text = "Saving in your desktop keyring…";
                    try { await AppleCredentials.SaveAsync(dev, personal, token); }
                    catch (Exception)
                    {
                        status.Text = "Apple accepted the tokens. Unlock your desktop keyring to save them or choose Use once.";
                        return;
                    }
                }
                if (token.IsCancellationRequested || closing) return;
                CloseDialog();
                if (save || loadSaved)
                {
                    prefs.Remove("preferFirefoxLibrary");
                    SaveSettings();
                }
                ApplyApi(api);
                Toast(api.Personal ? "Apple Music library connected." : "Apple Music catalog connected.");
            }
            catch (Exception) { status.Text = "Couldn’t reach Apple Music. Check your connection and try again."; }
            finally { form.IsEnabled = true; }
        }

        async void Forget()
        {
            form.IsEnabled = false;
            status.Text = "Disconnecting…";
            try
            {
                await AppleCredentials.ForgetAsync(token);
                if (token.IsCancellationRequested || closing) return;
                CloseDialog();
                ApplyApi(null);
                Toast("Direct API disconnected. Your library now uses Firefox.");
            }
            catch (Exception) { status.Text = "Couldn’t remove saved credentials. Unlock your keyring and try again."; }
            finally { form.IsEnabled = true; }
        }
    }
}
