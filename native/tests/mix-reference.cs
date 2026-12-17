// SPDX-License-Identifier: GPL-3.0-only
// Differential fixture producer. This is used only by mix-parity.py.
using PearMusic;

using var data = new BinaryWriter(new BufferedStream(Console.OpenStandardOutput(), 262144));
foreach (int sampleRate in new[] {44100, 48000, 96000}) {
    var mix = new AutoMix();
    void Emit(MixAction action, int deck, int milliseconds, bool adaptive, int silence) {
        mix.Send(new MixRequest(action, deck, milliseconds, adaptive, Energy: true));
        int length = sampleRate * 4;
        float[] al = new float[length], ar = new float[length], bl = new float[length],
            br = new float[length], l = new float[length], r = new float[length];
        for (int i = silence; i < length; ++i) {
            float pulse = i % (sampleRate / 2) < sampleRate / 20 ? .5f : .05f;
            float phase = MathF.Tau * i / sampleRate;
            al[i] = pulse * MathF.Sin(100 * phase);
            ar[i] = pulse * MathF.Cos(200 * phase);
            bl[i] = .89f * MathF.Sin(1247 * phase);
            br[i] = .85f * MathF.Cos(987 * phase);
        }
        mix.Render(sampleRate, al, ar, bl, br, l, r);
        foreach (int v in new[] {sampleRate,(int)action,deck,milliseconds,adaptive?1:0,
            length,mix.LastBeat,mix.MixFrames}) data.Write(v);
        foreach (var pair in new[] {(al,ar),(bl,br),(l,r)})
            for (int i = 0; i < length; ++i) {
                data.Write(pair.Item1[i]); data.Write(pair.Item2[i]);
            }
    }
    Emit(MixAction.Direct,0,0,false,0);
    Emit(MixAction.Overlap,1,2350,true,0);
    Emit(MixAction.Direct,0,0,false,0);
    Emit(MixAction.Echo,0,1200,true,sampleRate / 10);
    Emit(MixAction.Overlap,1,1000,false,0);
    Emit(MixAction.Clear,0,0,false,0);
}
