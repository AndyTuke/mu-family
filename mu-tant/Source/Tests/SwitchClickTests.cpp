// The mu-Tant voice's switches and levels do not click: a sine an octave or two down plays, something changes mid-note, and
// nothing above 2 kHz jumps out (Tests/ClickMeter.h).

#include "Audio/SynthVoice.h"
#include "Plugin/PluginProcessor.h"
#include "Tests/GoldenRender.h"      // mu-core: MockHost
#include "Tests/ParamJump.h"
#include "Tests/ProcessorSeamHelpers.h"
#include "Tests/ClickMeter.h"        // mu-core

using namespace mu_tant;

struct MuTantSwitchClickTests : juce::UnitTest
{
    MuTantSwitchClickTests() : juce::UnitTest("mu-Tant: switches do not click", "Clicks") {}

    static constexpr double kSr = 48000.0;
    static constexpr int kBlock = 256;

    // A low sine from osc 1 (osc 2 silent, but there to modulate), dark filters; `change` alters the config at block 40.
    template <typename Change>
    double run(mu_wavetable::WavetableBank& bank, Change&& change, VoiceConfig c = dark())
    {
        mu_tant::VoiceEngine e;
        e.setBank(&bank);
        e.prepare(kSr, kBlock);
        std::vector<float> all;
        juce::AudioBuffer<float> b(2, kBlock);
        for (int k = 0; k < 80; ++k)
        {
            if (k == 40) change(c);
            e.setConfig(c);
            b.clear();
            e.process(b, kBlock);
            all.insert(all.end(), b.getReadPointer(0), b.getReadPointer(0) + kBlock);
        }
        return mu_click::clickDb(all, kSr, 40 * kBlock);
    }

    static VoiceConfig dark()
    {
        VoiceConfig c;
        c.osc1Octave = c.osc2Octave = -2;
        c.osc2LevelDb = -60.0f;
        c.osc2Semi = 0;
        c.filterCutoff = c.filter2Cutoff = 20000.0f;
        c.filterRes = c.filter2Res = 0.0f;
        return c;
    }

    void check(const char* what, double db, double limit)
    {
        logMessage(juce::String(what) + ": click " + juce::String(db, 1) + " dB");
        expect(db < limit, juce::String(what) + ": " + juce::String(db, 1) + " dB");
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
        set("o1_oct", -2.0f); set("o1_pos", 0.0f); set("o2_oct", -2.0f); set("o2_pos", 0.0f); set("o2_lvl", -60.0f);
        set("flt_cut", 4000.0f); set("flt_res", 0.0f); set("gate_bypass", 1.0f);
        const auto jumps = mu_click::jumpEveryParam(p, pre, kSr, kBlock, [&](int n) { host.ppq += n * host.bpm / (60.0 * kSr); host.timeInSamples += n; }, { "xmod_index" });   // on its way to full depth it passes through brighter sounds than either end
        for (const auto& j : jumps)
            expect(j.worst < -42.0 || j.worst < j.settled + 2.0, j.id + ": jump " + juce::String(j.worst, 1) + " dB, settled " + juce::String(j.settled, 1) + " dB");
        p.setPlayHead(nullptr);
        p.releaseResources();
    }

    void runTest() override
    {
        presetJumps();

        mu_wavetable::WavetableBank bank;
        bank.loadFactoryBank();

        beginTest("levels, table, position and the cross-mod switches");
        check("osc 1 level", run(bank, [](auto& c) { c.osc1LevelDb = -40.0f; }), -45.0);
        check("slot level",  run(bank, [](auto& c) { c.levelDb = -40.0f; }), -45.0);
        auto fm = dark();
        fm.xmodIndex = 0.05f;
        check("phase mode PM to FM", run(bank, [](auto& c) { c.xmodPhaseMode = 0; }, fm), -45.0);
        check("sync on",             run(bank, [](auto& c) { c.sync = true; }), -45.0);
        auto am = dark();
        am.xmodDepth = 1.0f;
        check("AM to RM", run(bank, [](auto& c) { c.xmodAmpMode = 1; }, am), -45.0);

        beginTest("two oscillators in tune through the ring modulator carry no offset");
        mu_tant::VoiceEngine e;
        e.setBank(&bank);
        e.prepare(kSr, kBlock);
        auto rm = dark();
        rm.xmodDepth = 1.0f; rm.xmodAmpMode = 1;
        juce::AudioBuffer<float> b(2, kBlock);
        double mean = 0.0, power = 0.0;
        int count = 0;
        for (int k = 0; k < 400; ++k)
        {
            e.setConfig(rm);
            b.clear();
            e.process(b, kBlock);
            for (int i = 0; k >= 200 && i < kBlock; ++i, ++count) { const double v = b.getSample(0, i); mean += v; power += v * v; }
        }
        expect(std::abs(mean / count) < 0.03 * std::sqrt(power / count), "the ring modulator's output is centred");
    }
};
static MuTantSwitchClickTests muTantSwitchClickTests;
