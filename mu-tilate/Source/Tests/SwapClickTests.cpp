// The Phrase layer does not click (Tests/ClickMeter.h): a low sine loop plays through it while the tempo moves, the filter goes on
// and off, the transport stops, the loop is replaced and hits with long releases pile up.

#include "Plugin/MuTilateLimits.h"
#include "Sequencer/Phrase.h"
#include "Tests/ClickMeter.h"   // mu-core
#include "Tests/ParamHost.h"

using namespace mu_tilate;

struct MuTilateSwapClickTests : juce::UnitTest
{
    MuTilateSwapClickTests() : juce::UnitTest("mu-Tilate: no clicks", "mu-tilate") {}

    static constexpr double kSr = 48000.0;
    static constexpr int kBlock = 256;

    // Four bars' worth of a 50 Hz sine at `level` in one slice, hit at every beat of `hits`.
    static std::shared_ptr<PhraseData> loop(float level, std::initializer_list<double> hits)
    {
        constexpr int len = 8 * 48000;
        auto d = std::make_shared<PhraseData>();
        auto a = std::make_shared<juce::AudioBuffer<float>>(1, len);
        for (int i = 0; i < len; ++i) a->setSample(0, i, level * (float) std::sin(6.283185307 * 50.0 * i / kSr));
        d->audio = a;
        d->fileSampleRate = kSr;
        d->slices = SliceList(len);
        d->timeline = Timeline(16.0);
        for (double b : hits) d->timeline.place(0, b, 0.0);
        return d;
    }

    struct Rig
    {
        static juce::AudioProcessorValueTreeState::ParameterLayout layoutOf() { juce::AudioProcessorValueTreeState::ParameterLayout l; addLayerParams(l, 0, mu_tilate::kLimits.layers); return l; }
        ParamHost host { layoutOf() };
        Phrase layer;
        double beat = 0.0, bpm = 120.0;
        bool   playing = true;
        std::vector<float> all;

        Rig()
        {
            layer.bindParams(host.apvts, 0);
            layer.prepare(kSr, kBlock);
            set("mode", 0.0f);   // the loop at its own speed, whatever the tempo
        }
        void set(const juce::String& suffix, float v)
        {
            auto* p = host.apvts.getParameter(layerParamPrefix(0) + suffix);
            jassert(p != nullptr);
            p->setValueNotifyingHost(p->convertTo0to1(v));
        }
        // `spent`: the beats this block really takes when the tempo moves inside it (negative: what its own tempo gives).
        void block(double spent = -1.0)
        {
            auto c = mu_core::makeRenderContext();
            c.sampleRate = kSr; c.blockSize = c.preparedBlockSize = kBlock;
            c.bpm = bpm;
            c.beatsPerSample = bpm / 60.0 / kSr;
            c.startBeat = beat;
            c.callBeats = playing ? kBlock * c.beatsPerSample : 0.0;
            c.playing = playing ? 1 : 0;
            juce::AudioBuffer<float> out(2, kBlock);
            out.clear();
            layer.render(c, out, kBlock);
            if (playing) beat += spent >= 0.0 ? spent : kBlock * c.beatsPerSample;
            all.insert(all.end(), out.getReadPointer(0), out.getReadPointer(0) + kBlock);
        }
        void blocks(int n) { while (n-- > 0) block(); }
    };

    void check(const char* what, const Rig& r, int fromBlock, double limit = -45.0)
    {
        const double db = mu_click::clickDb(r.all, kSr, (size_t) (fromBlock * kBlock));
        logMessage(juce::String(what) + ": click " + juce::String(db, 1) + " dB");
        expect(db < limit, juce::String(what) + ": " + juce::String(db, 1) + " dB");
    }

    static float peak(const Rig& r, int fromBlock)
    {
        float p = 0.0f;
        for (size_t i = (size_t) (fromBlock * kBlock); i < r.all.size(); ++i) p = juce::jmax(p, std::abs(r.all[i]));
        return p;
    }

    void runTest() override
    {
        beginTest("a tempo change inside a block does not cut the slice, and no hit is skipped or doubled");
        {
            Rig r;
            r.layer.setData(loop(0.5f, { 0.0 }));
            r.blocks(20);
            r.block(kBlock * 130.0 / 60.0 / kSr);   // the host sped up on the way through this one
            r.bpm = 140.0;
            r.blocks(20);
            check("tempo change", r, 20);
            expect(peak(r, 30) > 0.45f, "the slice plays on");
        }

        beginTest("the filter's Off crossfades, and Stop fades through the filter");
        {
            Rig r;
            r.set("fCut", 40.0f);
            r.set("fType", 1.0f);
            r.layer.setData(loop(0.5f, { 0.0 }));
            r.blocks(20);
            r.set("fType", 0.0f);
            r.blocks(20);
            r.set("fType", 1.0f);
            r.blocks(20);
            check("filter off and on", r, 20);
            r.playing = false;
            r.blocks(20);
            check("stop", r, 60);
            expect(peak(r, 75) < 1.0e-3f, "and it is silent after");
        }

        beginTest("a replaced loop fades out, and the next hit plays the new one");
        {
            Rig r;
            r.layer.setData(loop(0.5f, { 0.0 }));
            r.blocks(20);
            r.layer.setData(loop(0.25f, { 1.0 }));
            r.blocks(10);
            check("loop swap", r, 20);
            expectEquals(peak(r, 23), 0.0f, "the old loop has gone");
            r.blocks(90);
            expectWithinAbsoluteError(peak(r, 100), 0.25f, 0.01f);
            r.layer.setData(nullptr);
            r.blocks(10);
            check("loop cleared", r, 120);
        }

        beginTest("hits with long releases never steal a sounding voice");
        {
            Rig r;
            r.set("ampR", 2000.0f);
            r.set("fadeIn", 20.0f);
            r.layer.setData(loop(0.2f, { 0.0, 0.2, 0.4, 0.6, 0.8, 1.0, 1.2, 1.4, 1.6, 1.8 }));
            r.blocks(200);
            check("long releases", r, 1);
        }
    }
};
static MuTilateSwapClickTests muTilateSwapClickTests;
