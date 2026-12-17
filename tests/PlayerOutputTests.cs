// SPDX-License-Identifier: GPL-3.0-only
using System.Diagnostics;
using PearMusic;

internal static class PlayerOutputTests
{
    public static void Run()
    {
        const string prefix = "WebDriver BiDi listening on ws://";
        if (FirefoxConnection.Endpoint(prefix + "127.0.0.1:38983")?.AbsoluteUri != "ws://127.0.0.1:38983/session" ||
            FirefoxConnection.Endpoint(prefix + "[::1]:59192")?.Port != 59192)
            throw new Exception("Missing Firefox loopback endpoint.");
        foreach (var host in new[] { "localhost:123", "0.0.0.0:123", "127.0.0.1:0", "127.0.0.1:65536",
            "127.0.0.1:123@elsewhere", "127.0.0.1:123/path", "127.0.0.1:123?extra", "[::1]:-1" })
            if (FirefoxConnection.Endpoint(prefix + host) != null) throw new Exception("Unexpected player endpoint.");

        var start = new ProcessStartInfo();
        start.Environment["PULSE_PROP"] = "example=hello";
        SpatialOutput.TagPlayer(start);
        if (!start.Environment["PULSE_PROP"]!.StartsWith("example=hello pear.session="))
            throw new Exception("Player stream tag missing.");
        const string inputs = """
            [{"index":7,"properties":{"application.name":"Firefox"}},
             {"index":8,"properties":{"pear.session":"other"}},
             {"index":9,"properties":{"pear.session":"mine"}},
             {"index":10,"properties":{"pear.session":"mine"}},{"index":11}]
            """;
        if (!SpatialOutput.Inputs(inputs, "mine").SequenceEqual(new uint[] { 9, 10 }))
            throw new Exception("Routing must only select this player's streams.");
        if (SpatialOutput.NewInput("Event 'new' on sink-input #17") != 17 ||
            SpatialOutput.NewInput("Event 'change' on sink-input #17") != null ||
            SpatialOutput.NewInput("Event 'new' on source-output #17") != null)
            throw new Exception("Only respond to newly created playback streams.");
        foreach (string name in new[] { "/tmp/f.wav", "hidden/../file.wav", "invalid\n.wav", ".hidden.wav", "a.mp3" })
        {
            try { ImpulseLibrary.Resolve(name); }
            catch (InvalidDataException) { continue; }
            throw new Exception("Unexpected impulse path.");
        }
        string graph = SpatialOutput.Graph("example", "/private/quote\".wav", 0.375);
        if (graph.Contains("quote\"") || !graph.Contains("channel = 0 gain = 0.375") ||
            !graph.Contains("channel = 1 gain = 0.375")) throw new Exception("Invalid stereo graph.");
        const string outputs = """
            [{"index":17,"name":"alsa_output.pci-0000_01_00.0.analog-stereo","description":"Laptop"},
             {"index":21,"name":"raop_output.Room.local.7000","description":"居間","properties":{"device.api":"raop"}},
             {"index":22,"name":"bluez_output.AA_BB.1","description":"Headphones"},
             {"index":23,"name":"pear-987654321"},{"index":24,"name":"output.monitor"},
             {"index":25,"name":"@DEFAULT_SINK@"},{"index":26,"name":"--help"},{"index":27,"name":"42"},
             {"index":28,"name":"duplicate"},{"index":29,"name":"duplicate"},{"index":"30","name":"invalid"},
             {"index":31,"name":"fake\" } playback.props = { "},null]
            """;
        var devices = SpatialOutput.Outputs(outputs);
        if (devices.Count != 3 || devices[0] is not { Index: 21, Label: "居間", Network: true } ||
            devices.Skip(1).Any(d => d.Network))
            throw new Exception("Output picker includes unsafe names, ambiguous devices or private nodes.");
        if (SpatialOutput.RemovedSink("Event 'remove' on sink #21") != 21 ||
            SpatialOutput.RemovedSink("Event 'remove' on sink-input #21") != null ||
            SpatialOutput.RemovedSink("Event 'change' on sink #21") != null)
            throw new Exception("Output disappearance must only match sink removal.");
        if (SpatialOutput.Inputs("""[{"index":1,"properties":{"pear.session":""}}]""", "").Any())
            throw new Exception("Empty session must never control other streams.");
        var routed = SpatialOutput.Graph("example", "/private/file.wav", .375, devices[0].Name);
        if (graph.Contains("target.object") || !routed.Contains("playback.props = { node.name = \"example-out\" node.passive = true target.object = \"raop_output.Room.local.7000\"") ||
            !routed.Contains("capture.props = { node.name = \"example\" media.class = Audio/Sink"))
            throw new Exception("Studio must keep a private input and route only its output.");
        foreach (var target in new[] { "pear-loop", "x\" }", "fake\nnode", "@DEFAULT_SINK@", "--help" })
        {
            try { SpatialOutput.Graph("example", "/private/file.wav", .5, target); }
            catch (InvalidDataException) { continue; }
            throw new Exception("Unexpected graph target.");
        }
    }
}
