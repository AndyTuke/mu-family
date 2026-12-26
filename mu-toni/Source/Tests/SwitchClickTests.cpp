// The mu-Toni voice's switches and levels do not click: a low sine is held, something changes, and nothing above 2 kHz jumps out
// (Tests/ClickMeter.h).

#include "Audio/ToniVoice.h"
#include "Plugin/PluginProcessor.h"
#include "Tests/GoldenRender.h"      // mu-core: MockHost
#include "Tests/ParamJump.h"
#include "Tests/ProcessorSeamHelpers.h"
#include "Tests/ClickMeter.h"   // mu-core

#include <chrono>
#include <functional>
#include <thread>

using namespace mu_toni;

struct MuToniSwitchClickTests : juce::UnitTest
{
    MuToniSwitchClickTests() : juce::UnitTest("mu-Toni: switches do not click", "mu-toni") {}

    static constexpr double kSr = 48000.0;
    static constexpr int kBlock = 256;

    static ToniVoiceParams dark()
    {
        ToniVoiceParams p;
        p.osc1Pos = p.osc2Pos = 0.0f;
        p.osc2Fine = 0.0f;
        p.osc2LevelDb = -60.0f;
        p.cutoff = 20000.0f;
        p.resonance = 0.0f;
        p.ampA = 0.05f;
        return p;
    }

    template <typename Change>
    void check(const char* what, Change&& change, ToniVoiceParams p = dark())
    {
        ToniVoice v;
        v.setBank(&bank);
        v.prepare(kSr, kBlock);
        v.setParams(p);
        v.noteOn(33);
        std::vector<float> all;
        juce::AudioBuffer<float> b(2, kBlock);
        for (int k = 0; k < 120; ++k)
        {
            if (k == 80) { change(p); v.setParams(p); }
            b.clear();
            v.process(b, kBlock);
            all.insert(all.end(), b.getReadPointer(0), b.getReadPointer(0) + kBlock);
        }
        const double db = mu_click::clickDb(all, kSr, 80 * kBlock);
        logMessage(juce::String(what) + ": click " + juce::String(db, 1) + " dB");
        expect(db < -45.0, juce::String(what) + ": " + juce::String(db, 1) + " dB");
    }

    void presetJumps()
    {
        beginTest("a preset landing on a held note: no parameter of the layer jumps");
        mu_seam_test::TempStorage storage;
        mu_seam_test::ScopedEnvVar quiet("MU_DETERMINISTIC_NOISE", "1");
        PluginProcessor p;
        mu_golden::MockHost host;
        host.bpm = 30.0;
        p.setPlayHead(&host);
        p.setRateAndBufferSizeDetails(kSr, kBlock);
        p.prepareToPlay(kSr, kBlock);
        const auto pre = layerParamPrefix(0);
        auto set = [&](const char* id, float v) { mu_seam_test::setParam(p.apvts, pre + id, v); };
        set("rate", 0.0f); set("gate", 100.0f); set("octs", 1.0f); set("chord", 0.0f); set("roct", 2.0f);
        set("o1_pos", 0.0f); set("o2_pos", 0.0f); set("o2l", -60.0f); set("cut", 4000.0f); set("res", 0.0f); set("feDep", 0.0f);
        set("aeA", 0.02f); set("aeS", 1.0f);
        const auto jumps = mu_click::jumpEveryParam(p, pre, kSr, kBlock, [&](int n) { host.ppq += n * host.bpm / (60.0 * kSr); host.timeInSamples += n; }, {});
        for (const auto& j : jumps)
            expect(j.worst < -42.0 || j.worst < j.settled + 2.0, j.id + ": jump " + juce::String(j.worst, 1) + " dB, settled " + juce::String(j.settled, 1) + " dB");
        p.setPlayHead(nullptr);
        p.releaseResources();
    }

    // One held low note on the second of two layers, the first muted, through the whole processor.
    struct HeldNote
    {
        HeldNote()
        {
            host.bpm = 30.0;
            p.setPlayHead(&host);
            p.setRateAndBufferSizeDetails(kSr, kBlock);
            p.prepareToPlay(kSr, kBlock);
            mu_seam_test::setParam(p.apvts, "ch0_mute", 1.0f);
            p.getStateInformation(oneLayer);
            p.addLayer();
            const auto pre = layerParamPrefix(1);
            auto set = [&](const char* id, float v) { mu_seam_test::setParam(p.apvts, pre + id, v); };
            set("rate", 0.0f); set("gate", 100.0f); set("octs", 1.0f); set("chord", 0.0f); set("roct", 2.0f);
            set("o1_pos", 0.0f); set("o2_pos", 0.0f); set("o2l", -60.0f); set("cut", 4000.0f); set("res", 0.0f); set("feDep", 0.0f);
            set("aeA", 0.02f); set("aeS", 1.0f);
            play(60);
        }
        ~HeldNote() { p.setPlayHead(nullptr); p.releaseResources(); }

        // Every host input channel carries a loud square, as a sidechain might.
        void play(int blocks, bool bypassed = false)
        {
            juce::AudioBuffer<float> b(juce::jmax(p.getTotalNumInputChannels(), p.getTotalNumOutputChannels()), kBlock);
            for (int k = 0; k < blocks; ++k)
            {
                juce::MidiBuffer midi;
                b.clear();
                for (int c = 0; c < p.getTotalNumInputChannels(); ++c)
                    for (int i = 0; i < kBlock; ++i) b.setSample(c, i, (i / 32) % 2 == 0 ? 0.8f : -0.8f);
                if (bypassed) p.processBlockBypassed(b, midi); else p.processBlock(b, midi);
                host.ppq += kBlock * host.bpm / (60.0 * kSr);
                host.timeInSamples += kBlock;
                heard.insert(heard.end(), b.getReadPointer(0), b.getReadPointer(0) + kBlock);
            }
        }
        float peakSince(size_t from) const { float m = 0.0f; for (size_t i = from; i < heard.size(); ++i) m = juce::jmax(m, std::abs(heard[i])); return m; }

        mu_seam_test::TempStorage storage;
        mu_seam_test::ScopedEnvVar quiet { "MU_DETERMINISTIC_NOISE", "1" };
        PluginProcessor p;
        mu_golden::MockHost host;
        juce::MemoryBlock oneLayer;
        std::vector<float> heard;
    };

    void bypassAndFewerLayers()
    {
        beginTest("the host's bypass fades out to silence and back in");
        {
            HeldNote n;
            const auto off = n.heard.size();
            expect(n.peakSince(off - 4000) > 0.01f, "the note sounds");
            n.play(20, true);
            expectEquals(n.peakSince(off + 4 * kBlock), 0.0f, "bypassed is silent, whatever the host's inputs carry");
            const auto on = n.heard.size();
            n.play(40);
            expect(n.peakSince(on + 4 * kBlock) > 0.01f, "the note is back");
            const double down = mu_click::clickDb({ n.heard.begin(), n.heard.begin() + (long long) on }, kSr, off), up = mu_click::clickDb(n.heard, kSr, on);
            logMessage("bypass: click " + juce::String(down, 1) + " dB, un-bypass " + juce::String(up, 1) + " dB");
            expect(down < -42.0 && up < -42.0, "bypass " + juce::String(down, 1) + " dB, un-bypass " + juce::String(up, 1) + " dB");
        }

        beginTest("a load with fewer layers fades the dropped layer out");
        {
            HeldNote n;
            const auto at = n.heard.size();
            n.p.setStateInformation(n.oneLayer.getData(), (int) n.oneLayer.getSize());
            n.play(40);
            expectEquals(n.p.getNumLayers(), 1);
            const double db = mu_click::clickDb(n.heard, kSr, at);
            logMessage("fewer layers: click " + juce::String(db, 1) + " dB");
            expect(db < -42.0, juce::String(db, 1) + " dB");
            expect(n.peakSince(at + 9600) < 1.0e-4f, "and it is gone within 200 ms");
        }
    }

    // Adding, duplicating or removing another layer while a host plays: the message thread edits, this thread is the audio.
    void layerEdits()
    {
        beginTest("a layer edit under a held note fades the sound out and back in");
        HeldNote n;
        n.host.bpm = 1.0;   // the new layer's own arpeggio may not reach a step and start playing
        const auto edit = [&](const char* what, std::function<void()> change)
        {
            const auto at = n.heard.size();
            std::atomic<bool> stop { false };
            std::thread audio([&]
            {
                // Real time, as a host runs: a block each 5.3 ms, and a suspended plugin gets silence.
                auto due = std::chrono::steady_clock::now();
                for (int k = 0; k < 400 && (! stop.load() || k < 60); ++k)
                {
                    const juce::ScopedLock sl(n.p.getCallbackLock());
                    if (n.p.isSuspended()) n.heard.insert(n.heard.end(), kBlock, 0.0f);
                    else n.play(1);
                    due += std::chrono::microseconds(5333);
                    std::this_thread::sleep_until(due);
                }
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            change();
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            stop.store(true);
            audio.join();
            const double db = mu_click::clickDb(n.heard, kSr, at);
            logMessage(juce::String(what) + ": click " + juce::String(db, 1) + " dB");
            expect(db < -42.0, juce::String(what) + ": " + juce::String(db, 1) + " dB");
            expect(n.peakSince(n.heard.size() - 4000) > 0.01f, juce::String(what) + ": the note is back");
        };
        edit("add a layer", [&] { n.p.addLayer(); });
        edit("remove it",   [&] { n.p.removeLayer(2); });
    }

    void runTest() override
    {
        presetJumps();
        bypassAndFewerLayers();
        layerEdits();

        bank.loadFactoryBank();
        beginTest("levels and the cross-mod switches on a held note");
        check("osc 1 level", [](auto& p) { p.osc1LevelDb = -40.0f; });
        check("amp level",   [](auto& p) { p.ampLevelDb = -40.0f; });
        check("sync on",     [](auto& p) { p.xmod.sync = true; });
        auto am = dark();
        am.xmod.depth = 1.0f;
        check("AM to RM", [](auto& p) { p.xmod.ampMode = 1; }, am);
        auto fm = dark();
        fm.xmod.index = 0.05f;
        check("phase mode", [](auto& p) { p.xmod.phaseMode = 0; }, fm);
    }

    mu_wavetable::WavetableBank bank;
};
static MuToniSwitchClickTests muToniSwitchClickTests;
