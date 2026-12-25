// The mu-Toni voice's switches and levels do not click: a low sine is held, something changes, and nothing above 2 kHz jumps out
// (Tests/ClickMeter.h).

#include "Audio/ToniVoice.h"
#include "Tests/ClickMeter.h"   // mu-core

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

    void runTest() override
    {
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
