// mu-Clid's voice (VoiceEngine) must not click when a hit lands on a sounding one, when a level or accent changes, or when its
// sample is replaced; its envelope times must follow the sample rate; and a knob moved during modulation must not drop it.

#include "Audio/VoiceEngine.h"
#include "ClickMeter.h"

#include <juce_core/juce_core.h>

namespace
{
    constexpr double kRate = 48000.0;
    constexpr int kFrames = 256;

    // A low tone that starts and stays smooth, so every click heard is the engine's.
    VoiceEngine::DecodedSample tone(double hz, double seconds = 3.0)
    {
        VoiceEngine::DecodedSample s;
        s.sampleRate = kRate;
        s.buffer.setSize(1, (int) (seconds * kRate));
        for (int i = 0; i < s.buffer.getNumSamples(); ++i)
        {
            const double t = (double) i / kRate, in = juce::jmin(1.0, t / 0.02);
            s.buffer.setSample(0, i, (float) (0.5 * in * in * (3.0 - 2.0 * in) * std::sin(6.283185307179586 * hz * t)));
        }
        return s;
    }

    // One second at a constant level: it shows the shape of a hit's start.
    VoiceEngine::DecodedSample step()
    {
        VoiceEngine::DecodedSample s;
        s.sampleRate = kRate;
        s.buffer.setSize(1, 48000);
        for (int i = 0; i < 48000; ++i) s.buffer.setSample(0, i, 0.5f);
        return s;
    }

    struct VoiceRig
    {
        explicit VoiceRig(const VoiceParams& p, int blockSize = kFrames) : params(p), block(blockSize)
        {
            engine.prepareToPlay(kRate, block);
            engine.installSample(tone(60.0));
            engine.setParams(p);
        }
        void run(int samples)
        {
            while (samples > 0)
            {
                const int n = juce::jmin(samples, block);
                juce::AudioBuffer<float> b(2, n);
                b.clear();
                engine.process(b, n);
                for (int i = 0; i < n; ++i) out.push_back(b.getSample(0, i));
                samples -= n;
            }
        }
        VoiceParams params;
        int block;
        VoiceEngine engine;
        std::vector<float> out;
    };

    VoiceParams darkVoice()
    {
        VoiceParams p;
        p.filterCutoff = 20000.0f;
        p.ampEnvAtk = 0.0f;
        p.ampEnvDec = 0.4f;
        p.ampEnvSus = 0.0f;
        return p;
    }
}

struct VoiceClickTests : juce::UnitTest
{
    VoiceClickTests() : juce::UnitTest("VoiceEngine: no clicks", "mu-core") {}

    void quiet(const VoiceRig& r, const juce::String& what, double limit = -45.0)
    {
        const double db = mu_click::clickDb(r.out, kRate);
        logMessage(what + ": click " + juce::String(db, 1) + " dB");
        expect(db < limit, what + ": " + juce::String(db, 1) + " dB");
    }

    void runTest() override
    {
        beginTest("a hit over a ringing one does not click: any attack, mono or poly, tied, or stealing a voice");
        for (const float attack : { 0.0f, 0.001f, 0.02f })
            for (const bool mono : { false, true })
                for (const bool tied : { false, true })
                {
                    auto p = darkVoice();
                    p.ampEnvAtk = attack;
                    p.voiceMono = mono;
                    VoiceRig r(p);
                    for (int hit = 0; hit < 24; ++hit)   // faster than the 3 s sample ends: poly runs out of voices too
                    {
                        r.engine.trigger(false, tied);
                        r.run((int) ((0.05 + 0.0137 * (hit % 7)) * kRate) + 131 * hit);
                    }
                    quiet(r, "attack " + juce::String(attack) + (mono ? " mono" : " poly") + (tied ? " tied" : ""));
                }

        beginTest("the first hit out of silence keeps its full attack: the rounding is only for joins");
        {
            VoiceRig r(darkVoice());
            r.engine.installSample(step());
            for (int hit = 0; hit < 2; ++hit)
            {
                const auto at = r.out.size();
                r.engine.trigger();
                r.run(2 * 48000);   // the sample and its envelope both end
                expect(r.out[at + 40] > 0.3f, "hit " + juce::String(hit) + " is up at once: " + juce::String(r.out[at + 40]));
            }
        }

        beginTest("with Sustain 0 a hit after the last one has decayed is as crisp as the first, though its sample still runs");
        for (const bool mono : { false, true })
        for (const int block : { 32, kFrames, 4096 })
        {
            auto p = darkVoice();
            p.ampEnvAtk = 0.0f;
            p.ampEnvDec = 0.02f;
            p.ampEnvSus = 0.0f;
            p.voiceMono = mono;
            VoiceRig r(p, block);
            r.engine.installSample(step());
            for (int hit = 0; hit < 4; ++hit)
            {
                const auto at = (long long) r.out.size();
                r.engine.trigger();
                r.run(4096);
                // Up within three samples and staying there; a softened start takes about forty.
                const float lowest = *std::min_element(r.out.begin() + at + 2, r.out.begin() + at + 60);
                expect(lowest > 0.35f, "hit " + juce::String(hit) + (mono ? " mono" : " poly") + " block " + juce::String(block)
                                       + ": lowest " + juce::String(lowest, 3));
            }
        }

        beginTest("level, accent and sustain changes on a sounding voice glide");
        {
            auto p = darkVoice();
            p.ampEnvSus = 1.0f;
            p.accentDb = 12.0f;
            p.ampLevel = -12.0f;
            VoiceRig r(p);
            r.engine.trigger();
            r.run(20000);
            for (int i = 0; i < 16; ++i)
            {
                r.params.ampLevel = i % 2 ? -12.0f : -18.0f;
                r.engine.setParams(r.params);
                r.run(1777);
                r.params.ampEnvSus = i % 2 ? 1.0f : 0.6f;
                r.engine.setParams(r.params);
                r.run(1531);
            }
            quiet(r, "level and sustain");
            VoiceRig a(p);
            for (int hit = 0; hit < 16; ++hit) { a.engine.trigger(hit % 2 == 1, true); a.run(4801 + 97 * hit); }
            quiet(a, "accent", -40.0);
        }

        beginTest("replacing or clearing the sample while it sounds fades the old one out, and the next hit plays the new");
        {
            VoiceRig r(darkVoice());
            r.params.ampEnvSus = 1.0f;
            r.engine.setParams(r.params);
            r.engine.trigger();
            r.run(9973);
            r.engine.installSample(tone(90.0));
            r.run(4096);
            const float after = std::abs(r.out.back());
            r.engine.trigger();
            r.run(12011);
            expect(after < 1.0e-6f, "the old sample has gone");
            expect(*std::max_element(r.out.end() - 2000, r.out.end()) > 0.3f, "the new one plays");
            r.engine.clearSample();
            r.run(4096);
            quiet(r, "sample swap");
            expect(! r.engine.hasSample());
        }

        beginTest("the envelope keeps its times when the sample rate changes without a parameter change");
        for (const double rate : { 44100.0, 96000.0 })
        {
            mu_env::Adsr e;
            e.setSampleRate(48000.0);
            e.setParameters({ 0.0f, 0.5f, 0.0f, 0.1f });
            e.setSampleRate(rate);
            e.noteOn();
            for (int i = 0; i < (int) (0.25 * rate); ++i) e.getNextSample();
            expectWithinAbsoluteError(e.getNextSample(), 0.5f, 0.01f);
        }

        beginTest("a note from silence is juce::ADSR's, sample for sample");
        {
            juce::ADSR ref;
            mu_env::Adsr e;
            const juce::ADSR::Parameters p { 0.003f, 0.05f, 0.4f, 0.08f };
            ref.setSampleRate(kRate); ref.setParameters(p);
            e.setSampleRate(kRate);   e.setParameters(p);
            ref.noteOn(); e.noteOn();
            bool same = true;
            for (int i = 0; i < 12000; ++i)
            {
                if (i == 6000) { ref.noteOff(); e.noteOff(); }
                same = same && ref.getNextSample() == e.getNextSample();
            }
            expect(same && ! e.isActive());
        }

        beginTest("a parameter change while modulated values are in use does not drop the modulation");
        {
            VoiceRig r(darkVoice());
            auto modulated = r.params;
            modulated.ampLevel = -60.0f;   // the modulator holds the voice silent
            r.engine.trigger();
            r.engine.setActiveParams(modulated, true);
            r.run(2048);
            const auto from = r.out.size();
            for (int i = 0; i < 8; ++i) { r.engine.setParams(r.params); r.run(kFrames); }
            expect(*std::max_element(r.out.begin() + (long long) from, r.out.end()) < 1.0e-6f, "still silent");
            r.engine.setActiveParams(r.params, false);
            r.params.ampLevel = 0.0f;
            r.engine.setParams(r.params);
            r.run(2048);
            expect(*std::max_element(r.out.end() - 1024, r.out.end()) > 0.1f, "handed back to the knobs");
        }
    }
};

static VoiceClickTests voiceClickTests;
