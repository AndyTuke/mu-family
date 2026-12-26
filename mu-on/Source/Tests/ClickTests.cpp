// The mu-On engines and a Track's own switches do not click: a dark sound plays, something changes, and nothing above 2 kHz jumps
// out (Tests/ClickMeter.h).

#include "Audio/BassEngine.h"
#include "Audio/ChordEngine.h"
#include "Audio/FmPercEngine.h"
#include "Audio/KickEngine.h"
#include "Audio/RumbleEngine.h"

#include "Plugin/PluginProcessor.h"
#include "Tests/GoldenRender.h"      // mu-core: MockHost
#include "Tests/ParamJump.h"
#include "Tests/ProcessorSeamHelpers.h"
#include "Tests/ClickMeter.h"        // mu-core


using namespace mu_on;

struct MuOnClickTests : juce::UnitTest
{
    MuOnClickTests() : juce::UnitTest("mu-On: no clicks", "Clicks") {}

    static constexpr double kSr = 48000.0;
    static constexpr int kBlock = 256;

    // `blocks` blocks from `render(buffer, block index)`, the left side end to end.
    template <typename Render>
    static std::vector<float> play(int blocks, Render&& render)
    {
        std::vector<float> all;
        juce::AudioBuffer<float> b(2, kBlock);
        for (int k = 0; k < blocks; ++k)
        {
            b.clear();
            render(b, k);
            all.insert(all.end(), b.getReadPointer(0), b.getReadPointer(0) + kBlock);
        }
        return all;
    }

    void check(const char* what, const std::vector<float>& s, int fromBlock, double limitDb)
    {
        const double db = mu_click::clickDb(s, kSr, (size_t) (fromBlock * kBlock));
        logMessage(juce::String(what) + ": click " + juce::String(db, 1) + " dB");
        expect(db < limitDb, juce::String(what) + ": " + juce::String(db, 1) + " dB");
    }

    void bass()
    {
        auto set = [](BassEngine& e, int wave, float atk) { e.setParams(50.0f, wave, 0.0f, 150.0f, 0.0f, 0.0f, 100.0f, atk, 500.0f, 1.0f, 0.0f); };
        beginTest("Bass: a wave change on a held note crossfades");
        BassEngine e;
        e.prepare(kSr, kBlock);
        set(e, BassEngine::Sine, 5.0f);
        e.trigger(1.0f);
        check("bass sine to square", play(60, [&](auto& b, int k) { if (k == 40) set(e, BassEngine::Square, 5.0f); e.render(b, kBlock); }), 40, -52.0);

        beginTest("Bass: a new note over a held one crossfades, and never plays both levels at once");
        BassEngine r;
        r.prepare(kSr, kBlock);
        set(r, BassEngine::Sine, 0.1f);
        r.trigger(1.0f);
        const auto s = play(60, [&](auto& b, int k) { if (k == 40) r.trigger(1.0f, 60); r.render(b, kBlock); });
        const auto peak = [&s](int from, int to) { float p = 0.0f; for (int i = from * kBlock; i < to * kBlock; ++i) p = juce::jmax(p, std::abs(s[(size_t) i])); return p; };
        expect(peak(40, 60) < 1.1f * peak(30, 40), "no louder at the join");
        check("bass retrigger", s, 40, -50.0);
    }

    void chord()
    {
        auto set = [](ChordEngine& e, int wave) { e.setParams(wave, 150.0f, 0.0f, 0.0f, 0.0f, 100.0f, 20.0f, 500.0f, 1.0f, 200.0f, 1.0f, 0.0f, 100.0f, 0, 0); };
        beginTest("Chord: a wave change on a held chord crossfades, and a narrow pulse is centred");
        ChordEngine e;
        e.prepare(kSr, kBlock);
        set(e, ChordEngine::Saw);
        e.trigger(1.0f, 0, ChordHit {});
        const auto s = play(200, [&](auto& b, int k) { if (k == 40) set(e, ChordEngine::Pulse); e.render(b, kBlock); });
        check("chord saw to pulse", s, 40, -42.0);
        double mean = 0.0, rms = 0.0;
        for (size_t i = (size_t) (60 * kBlock); i < s.size(); ++i) { mean += s[i]; rms += s[i] * s[i]; }
        const double count = (double) (s.size() - (size_t) (60 * kBlock));
        expect(std::abs(mean / count) < 0.05 * std::sqrt(rms / count), "the pulse carries no offset");
    }

    void drums()
    {
        beginTest("Kick: Drive leaving 0 on a ringing hit does not step");
        for (const float drive : { 0.02f, 1.0f })
        {
            KickEngine k;
            k.prepare(kSr);
            k.setParams(50.0f, 0.0f, 20.0f, 2000.0f, 0.0f);
            k.trigger(1.0f);
            check("kick drive", play(30, [&](auto& b, int i) { if (i == 5) k.setParams(50.0f, 0.0f, 20.0f, 2000.0f, drive); k.render(b, kBlock); }), 5, -45.0);
        }

        beginTest("FM Perc: a hit over a ringing one is no sharper than a hit from silence, and Fold leaving 0 do not click");
        for (const float velocity : { 0.2f, 1.0f })
        {
            FmPercEngine f;
            f.prepare(kSr, kBlock);
            f.setParams(0, 60.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.0f);
            f.trigger(1.0f);
            const auto s = play(30, [&](auto& b, int i) { if (i == 10) f.trigger(velocity, 77); f.render(b, kBlock); });
            const std::vector<float> first(s.begin(), s.begin() + 10 * kBlock);
            check("fm perc retrigger", s, 10, mu_click::clickDb(first, kSr) + 1.0);
        }
        FmPercEngine f;
        f.prepare(kSr, kBlock);
        f.setParams(0, 60.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f, 0.0f, 0.0f);
        f.trigger(1.0f);
        check("fm perc fold", play(30, [&](auto& b, int i) { if (i == 10) f.setParams(0, 60.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f, 0.05f, 0.0f); f.render(b, kBlock); }), 10, -50.0);
    }

    void rumble()
    {
        beginTest("Rumble: a cliff in the bar envelope is a short ramp");
        RumbleEngine r;
        r.prepare(kSr, kBlock);
        juce::AudioBuffer<float> in(2, kBlock);
        double ph = 0.0;
        check("rumble envelope", play(60, [&](auto& b, int k)
        {
            for (int i = 0; i < kBlock; ++i, ph += 6.283185307 * 50.0 / kSr) for (int c = 0; c < 2; ++c) in.setSample(c, i, 0.5f * (float) std::sin(ph));
            r.setParams(120.0, 0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.0f, 1000.0f, 20000.0f, 0.0f);
            r.setBarEnvLevel(k < 40 ? 1.0f : 0.0f);
            r.render(in, b, kBlock);
        }), 40, -45.0);

        beginTest("Rumble: its knobs, and a tempo change, do not click on a sounding feed");
        struct Knobs { double bpm = 120.0; float drive = 0.0f, tap1 = 0.0f, tap2 = 0.0f, tap3 = 0.0f, mix = 0.0f, feedback = 0.0f; };
        const auto change = [&](const char* what, Knobs from, Knobs to)
        {
            RumbleEngine e;
            e.prepare(kSr, kBlock);
            double phase = 0.0;
            check(what, play(200, [&](auto& b, int k)
            {
                for (int i = 0; i < kBlock; ++i, phase += 6.283185307 * 50.0 / kSr) for (int c = 0; c < 2; ++c) in.setSample(c, i, 0.3f * (float) std::sin(phase));
                const auto& q = k < 150 ? from : to;
                e.setParams(q.bpm, q.drive, q.tap1, q.tap2, q.tap3, 0.5f, q.mix, 1000.0f, 20000.0f, 0.0f, 1000.0f, q.feedback);
                e.setBarEnvLevel(1.0f);
                e.render(in, b, kBlock);
            }), 150, -45.0);
        };
        Knobs k;
        auto to = k; to.drive = 0.8f;    change("rumble drive on", k, to);   change("rumble drive off", to, k);
        to = k; to.tap1 = to.tap3 = 1.0f; change("rumble taps on", k, to);   change("rumble taps off", to, k);
        auto fast = to; fast.bpm = 133.0; change("rumble tempo", to, fast);
        to = k; to.mix = 1.0f;           change("rumble mix on", k, to);     change("rumble mix off", to, k);
        k.tap1 = 1.0f; to = k; to.feedback = 0.8f; change("rumble feedback on", k, to); change("rumble feedback off", to, k);

        beginTest("Rumble: Mix at 0 lets the reverb tail go, so turning it up again does not play old sound");
        RumbleEngine e;
        e.prepare(kSr, kBlock);
        juce::AudioBuffer<float> none(2, kBlock);
        none.clear();
        const auto s = play(60, [&](auto& b, int block)
        {
            e.setParams(120.0, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f, block < 10 || block >= 40 ? 1.0f : 0.0f, 18000.0f, 20000.0f, 0.0f);
            e.setBarEnvLevel(1.0f);
            e.render(block < 10 ? in : none, b, kBlock);
        });
        float old = 0.0f;
        for (size_t i = (size_t) (40 * kBlock); i < s.size(); ++i) old = juce::jmax(old, std::abs(s[i]));
        expectEquals(old, 0.0f, "nothing left of the old tail");
    }

    static mu_core::RenderContext call(int block, bool playing, bool stopped)
    {
        auto c = mu_core::makeRenderContext();
        c.sampleRate = kSr;
        c.blockSize = c.preparedBlockSize = kBlock;
        c.bpm = 120.0;
        c.beatsPerSample = 2.0 / kSr;
        c.startBeat = block * kBlock * c.beatsPerSample;
        c.callBeats = kBlock * c.beatsPerSample;
        c.playing = playing ? 1 : 0;
        c.justStopped = stopped ? 1 : 0;
        return c;
    }

    // A held 50 Hz sine Bass on a Track, `change(processor, block)` called before each block; the transport stops at `stopAt`.
    template <typename Change>
    std::vector<float> heldBass(int stopAt, Change&& change)
    {
        mu_seam_test::TempStorage storage;
        PluginProcessor p;
        auto set = [&](const char* id, float v) { mu_seam_test::setParam(p.apvts, engineParamId(0, EngineType::Bass, id), v); };
        mu_seam_test::setParam(p.apvts, layerParamId(0, "eng"), (float) toIndex(EngineType::Bass));
        set("wave", 0.0f); set("sub", 0.0f); set("cut", 150.0f); set("res", 0.0f); set("env", 0.0f);
        set("sus", 1.0f); set("drive", 0.0f); set("atk", 20.0f);
        auto& t = p.getTrack(0);
        t.prepare(kSr, kBlock);
        for (int s = 0; s < StepRow::kMaxSteps; ++s) { t.row.setOn(s, s < 16); t.row.setTied(s, s > 0 && s < 16); }
        return play(60, [&](auto& b, int k) { change(p, k); t.render(call(k, k < stopAt, k == stopAt), b, kBlock); });
    }

    void track()
    {
        beginTest("Track: Stop, a change of engine and the insert going to None fade a held note instead of cutting it");
        const auto stopped = heldBass(45, [](auto&, int) {});
        check("stop", stopped, 45, -45.0);
        float late = 0.0f;
        for (size_t i = (size_t) (47 * kBlock); i < stopped.size(); ++i) late = juce::jmax(late, std::abs(stopped[i]));
        expectEquals(late, 0.0f, "silent once the fade is over");

        check("engine change", heldBass(1000, [](PluginProcessor& p, int k)
        {
            if (k == 45) mu_seam_test::setParam(p.apvts, layerParamId(0, "eng"), (float) toIndex(EngineType::Rumble));   // silent with no source
        }), 45, -45.0);

        check("insert to None", heldBass(1000, [](PluginProcessor& p, int k)
        {
            if (k == 0)  { mu_seam_test::setParam(p.apvts, layerParamId(0, "drvChar"), 1.0f); mu_seam_test::setParam(p.apvts, layerParamId(0, "insP1"), 100.0f); }
            if (k == 45) mu_seam_test::setParam(p.apvts, layerParamId(0, "drvChar"), 0.0f);
        }), 45, -45.0);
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
        auto bass = [&](const char* id, float v) { mu_seam_test::setParam(p.apvts, engineParamId(0, EngineType::Bass, id), v); };
        set("eng", (float) toIndex(EngineType::Bass));
        bass("wave", 0.0f); bass("sub", 0.0f); bass("cut", 150.0f); bass("res", 0.0f); bass("env", 0.0f);
        bass("sus", 1.0f); bass("drive", 0.0f); bass("atk", 20.0f);
        for (int s = 0; s < StepRow::kMaxSteps; ++s) { p.getTrack(0).row.setOn(s, s < 16); p.getTrack(0).row.setTied(s, s > 0 && s < 16); }
        const auto jumps = mu_click::jumpEveryParam(p, pre, kSr, kBlock, [&](int n) { host.ppq += n * host.bpm / (60.0 * kSr); host.timeInSamples += n; }, {});
        for (const auto& j : jumps)
            expect(j.worst < -42.0 || j.worst < j.settled + 2.0, j.id + ": jump " + juce::String(j.worst, 1) + " dB, settled " + juce::String(j.settled, 1) + " dB");
        p.setPlayHead(nullptr);
        p.releaseResources();
    }

    void runTest() override { presetJumps(); bass(); chord(); drums(); rumble(); track(); }
};
static MuOnClickTests muOnClickTests;
