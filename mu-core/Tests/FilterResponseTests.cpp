// Filter response tests: the measured behaviour of the voice filter algorithms and of MultiModeFilter, pinned so a change
// that moves a cutoff, a passband level or a transition shows up here and not only by ear.
//
// Linear responses are measured from an impulse response (a small impulse, so the ladder's saturators stay linear) by a
// DFT at the frequency asked for; level-dependent ones from a steady sine projected onto its own frequency over a whole
// number of cycles. Every input is fixed (no random seeds beyond juce::Random with a constant), so runs are repeatable.

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include "Audio/Filters/Lp24Filter.h"
#include "Audio/Filters/Hp24Filter.h"
#include "Audio/Filters/Bp24Filter.h"
#include "Audio/Filters/Lp6Filter.h"
#include "Audio/Filters/Hp6Filter.h"
#include "Audio/Filters/Ap12Filter.h"
#include "Audio/Filters/PeakFilter.h"
#include "Audio/Filters/LowShelfFilter.h"
#include "Audio/Filters/HighShelfFilter.h"
#include "Audio/Filters/Notch12Filter.h"
#include "Audio/Filters/Notch24Filter.h"
#include "Audio/MultiModeFilter.h"

#include <cmath>
#include <complex>
#include <functional>
#include <limits>
#include <vector>

namespace
{
    constexpr double kPi = 3.14159265358979323846;

    double toDb(double g) { return 20.0 * std::log10(juce::jmax(1.0e-12, g)); }

    // The impulse response of one algorithm at a fixed cutoff and resonance, scaled back to a unit impulse.
    std::vector<double> impulseResponse(FilterAlgorithmBase& f, double sr, int n, float cutoff, float res, float amp = 1.0e-3f)
    {
        f.prepare(sr, n, 1);
        juce::AudioBuffer<float> buf(1, n);
        buf.clear();
        buf.setSample(0, 0, amp);
        f.process(buf, n, 1, cutoff, res);
        std::vector<double> h((size_t) n);
        for (int i = 0; i < n; ++i) h[(size_t) i] = (double) buf.getSample(0, i) / (double) amp;
        return h;
    }

    // |H(f)| from an impulse response: its DFT at one frequency, by a rotating phasor.
    double magnitudeAt(const std::vector<double>& h, double hz, double sr)
    {
        const std::complex<double> rot = std::polar(1.0, -2.0 * kPi * hz / sr);
        std::complex<double> ph(1.0, 0.0), acc(0.0, 0.0);
        for (double x : h) { acc += x * ph; ph *= rot; }
        return std::abs(acc);
    }

    // The RBJ cookbook biquad's magnitude at a frequency (the reference the state-variable EQs must match).
    double biquadMagnitude(const double b[3], const double a[3], double hz, double sr)
    {
        const std::complex<double> z1 = std::polar(1.0, -2.0 * kPi * hz / sr), z2 = z1 * z1;
        return std::abs((b[0] + b[1] * z1 + b[2] * z2) / (a[0] + a[1] * z1 + a[2] * z2));
    }

    enum class Rbj { allPass, peak, lowShelf, highShelf };

    // RBJ Audio EQ Cookbook coefficients (gain in dB, Q form: alpha = sin w0 / 2Q), in double.
    double rbjMagnitude(Rbj kind, double fc, double q, double gainDb, double hz, double sr)
    {
        const double A = std::pow(10.0, gainDb / 40.0), w0 = 2.0 * kPi * fc / sr, cw = std::cos(w0);
        const double alpha = std::sin(w0) / (2.0 * q), sa = 2.0 * std::sqrt(A) * alpha;
        double b[3], a[3];
        switch (kind)
        {
            case Rbj::allPass:   b[0] = 1 - alpha; b[1] = -2 * cw; b[2] = 1 + alpha; a[0] = 1 + alpha; a[1] = -2 * cw; a[2] = 1 - alpha; break;
            case Rbj::peak:      b[0] = 1 + alpha * A; b[1] = -2 * cw; b[2] = 1 - alpha * A; a[0] = 1 + alpha / A; a[1] = -2 * cw; a[2] = 1 - alpha / A; break;
            case Rbj::lowShelf:
                b[0] = A * ((A + 1) - (A - 1) * cw + sa); b[1] = 2 * A * ((A - 1) - (A + 1) * cw); b[2] = A * ((A + 1) - (A - 1) * cw - sa);
                a[0] = (A + 1) + (A - 1) * cw + sa;       a[1] = -2 * ((A - 1) + (A + 1) * cw);   a[2] = (A + 1) + (A - 1) * cw - sa;
                break;
            case Rbj::highShelf:
                b[0] = A * ((A + 1) + (A - 1) * cw + sa); b[1] = -2 * A * ((A - 1) + (A + 1) * cw); b[2] = A * ((A + 1) + (A - 1) * cw - sa);
                a[0] = (A + 1) - (A - 1) * cw + sa;       a[1] = 2 * ((A - 1) - (A + 1) * cw);      a[2] = (A + 1) - (A - 1) * cw - sa;
                break;
        }
        return biquadMagnitude(b, a, hz, sr);
    }

    // The gain of a block processor at one frequency, from a steady sine: settle half a second, then project one second
    // (a whole number of cycles for an integer frequency) onto the sine's own frequency.
    using BlockFn = std::function<void (juce::AudioBuffer<float>&, int)>;
    double sineGain(const BlockFn& process, double hz, double sr, float amp, int block = 480)
    {
        const int settle = (int) (0.5 * sr), measure = (int) sr;
        std::complex<double> acc(0.0, 0.0);
        juce::AudioBuffer<float> buf(1, block);
        for (int start = 0; start < settle + measure; start += block)
        {
            // One block of the sine, filtered, then the measured part accumulated.
            for (int i = 0; i < block; ++i)
                buf.setSample(0, i, amp * (float) std::sin(2.0 * kPi * hz * (double) (start + i) / sr));
            process(buf, block);
            for (int i = 0; i < block; ++i)
                if (start + i >= settle)
                    acc += (double) buf.getSample(0, i) * std::polar(1.0, -2.0 * kPi * hz * (double) (start + i) / sr);
        }
        return 2.0 * std::abs(acc) / (double) measure / (double) amp;
    }

    // One block of a sine at a running sample position.
    void fillSine(juce::AudioBuffer<float>& buf, int n, long long& pos, double hz, double sr, float amp)
    {
        for (int i = 0; i < n; ++i, ++pos)
            for (int ch = 0; ch < buf.getNumChannels(); ++ch)
                buf.setSample(ch, i, amp * (float) std::sin(2.0 * kPi * hz * (double) pos / sr));
    }
}

class FilterResponseTest : public juce::UnitTest
{
public:
    FilterResponseTest() : juce::UnitTest ("Filter response", "DSP") {}

    void runTest() override
    {
        ladderPeakTracksCutoff();
        ladderFollowsCutoffJump();
        highPassPassbands();
        bandPassCentre();
        svfEqMatchesRbj();
        onePoleCutoffExact();
        typeSwitchIsSmooth();
        steppedCutoffGlides();
        notchOversizeBlock();
        nonFiniteInputRecovers();
        selfOscillationBounded();
    }

private:
    // The LP24's resonant peak sits at the cutoff at every setting and sample rate (the unit-delay ladder it replaced drifted
    // flat as the cutoff rose). At resonance 0.95 the analogue peak is about 1 % below the cutoff; 3 % allows for that.
    void ladderPeakTracksCutoff()
    {
        for (double sr : { 48000.0, 96000.0 })
            for (float fc : { 1000.0f, 5000.0f, 12000.0f })
            {
                beginTest ("LP24 resonant peak at the cutoff: " + juce::String(fc, 0) + " Hz at " + juce::String(sr / 1000.0, 0) + " kHz");
                Lp24Filter f;
                const auto h = impulseResponse(f, sr, 32768, fc, 0.95f);

                // Scan 0.7..1.3 x the cutoff in 0.1 % steps for the largest magnitude.
                double bestHz = 0.0, bestMag = 0.0;
                for (int s = 0; s <= 600; ++s)
                {
                    const double hz = fc * (0.7 + 0.001 * s);
                    const double m  = magnitudeAt(h, hz, sr);
                    if (m > bestMag) { bestMag = m; bestHz = hz; }
                }
                const double err = std::abs(bestHz / fc - 1.0);
                logMessage("  peak at " + juce::String(bestHz, 1) + " Hz (" + juce::String(100.0 * (bestHz / fc - 1.0), 2) + " %), "
                           + juce::String(toDb(bestMag), 1) + " dB");
                expect (err < 0.03, "LP24 peak " + juce::String(bestHz, 1) + " Hz is more than 3 % from the cutoff " + juce::String(fc, 0));
            }
    }

    // A cutoff jump takes effect at once (the JUCE ladder smoothed its cutoff over 50 ms internally, so an envelope or a
    // sequenced cutoff lagged): the algorithm reaches the new response inside the call that carries it, and
    // MultiModeFilter, which glides across one call, by the next call.
    void ladderFollowsCutoffJump()
    {
        constexpr double sr = 48000.0;
        constexpr int ns = 512;
        constexpr double hz = 4000.0;

        // The steady peak of a 4 kHz sine through LP24 at 10 kHz, the level a jumped filter should reach.
        auto steadyPeak = [&](auto& run)
        {
            long long pos = 0; float peak = 0.0f;
            for (int b = 0; b < 40; ++b)
            {
                juce::AudioBuffer<float> buf(1, ns); fillSine(buf, ns, pos, hz, sr, 0.1f);
                run(buf, 10000.0f);
                if (b == 39) peak = buf.getMagnitude(0, ns / 2, ns / 2);
            }
            return peak;
        };

        beginTest ("LP24 algorithm: a cutoff jump 200 Hz -> 10 kHz is heard within the same block");
        {
            Lp24Filter ref; ref.prepare(sr, ns, 1);
            auto runRef = [&](juce::AudioBuffer<float>& b, float c) { ref.process(b, ns, 1, c, 0.2f); };
            const float steady = steadyPeak(runRef);

            Lp24Filter f; f.prepare(sr, ns, 1);
            long long pos = 0;
            for (int b = 0; b < 20; ++b) { juce::AudioBuffer<float> buf(1, ns); fillSine(buf, ns, pos, hz, sr, 0.1f); f.process(buf, ns, 1, 200.0f, 0.2f); }
            juce::AudioBuffer<float> buf(1, ns); fillSine(buf, ns, pos, hz, sr, 0.1f);
            f.process(buf, ns, 1, 10000.0f, 0.2f);
            const float late = buf.getMagnitude(0, ns / 2, ns / 2);   // the second half of the jump block
            logMessage("  second half of the jump block: " + juce::String(late, 4) + " (steady " + juce::String(steady, 4) + ")");
            expect (late > 0.9f * steady, "LP24 lags a cutoff jump: " + juce::String(late, 4) + " vs steady " + juce::String(steady, 4));
        }

        beginTest ("MultiModeFilter LP24: a cutoff jump is complete by the next block");
        {
            MultiModeFilter ref; ref.prepare(sr, ns, 1); ref.setType(4); ref.setResonance(0.2f);
            auto runRef = [&](juce::AudioBuffer<float>& b, float c) { ref.setCutoff(c); ref.process(b, ns, 1); };
            const float steady = steadyPeak(runRef);

            MultiModeFilter f; f.prepare(sr, ns, 1); f.setType(4); f.setResonance(0.2f); f.setCutoff(200.0f);
            long long pos = 0;
            for (int b = 0; b < 20; ++b) { juce::AudioBuffer<float> buf(1, ns); fillSine(buf, ns, pos, hz, sr, 0.1f); f.process(buf, ns, 1); }
            f.setCutoff(10000.0f);
            float next = 0.0f;
            for (int b = 0; b < 2; ++b)   // the glide block, then the one after it
            {
                juce::AudioBuffer<float> buf(1, ns); fillSine(buf, ns, pos, hz, sr, 0.1f); f.process(buf, ns, 1);
                if (b == 1) next = buf.getMagnitude(0, ns / 2, ns / 2);
            }
            logMessage("  block after the jump: " + juce::String(next, 4) + " (steady " + juce::String(steady, 4) + ")");
            expect (next > 0.95f * steady, "MultiModeFilter LP24 still gliding a block after the jump: " + juce::String(next, 4));
        }
    }

    // HP24 has a unity passband (the JUCE ladder's was +1.6 dB) at any resonance, and the low cut is a flat 4-pole
    // Butterworth: 0 dB far above its corner, -3 dB at it.
    void highPassPassbands()
    {
        constexpr double sr = 48000.0;
        for (float res : { 0.0f, 0.5f, 1.0f })
        {
            beginTest ("HP24 passband within 0.2 dB at 10 kHz (cutoff 200 Hz, resonance " + juce::String(res, 1) + ", 0.1 sine)");
            Hp24Filter f; f.prepare(sr, 480, 1);
            const double g = toDb(sineGain([&](juce::AudioBuffer<float>& b, int n) { f.process(b, n, 1, 200.0f, res); }, 10000.0, sr, 0.1f));
            logMessage("  HP24 passband " + juce::String(g, 3) + " dB");
            expect (std::abs(g) < 0.2, "HP24 passband " + juce::String(g, 3) + " dB");
        }

        // The main filter is the all-pass (flat magnitude), so the level measured is the low cut's alone.
        auto lowCutGain = [&](float cornerHz, double hz)
        {
            MultiModeFilter f; f.prepare(sr, 480, 1);
            f.setType(9); f.setCutoff(1000.0f); f.setResonance(0.3f); f.setLowCut(cornerHz);
            return toDb(sineGain([&](juce::AudioBuffer<float>& b, int n) { f.process(b, n, 1); }, hz, sr, 0.1f));
        };
        for (float corner : { 100.0f, 1000.0f })
        {
            beginTest ("Low cut at " + juce::String(corner, 0) + " Hz: 0 dB passband, -3 dB at the corner");
            const double pass = lowCutGain(corner, corner * 20.0), atCorner = lowCutGain(corner, corner);
            logMessage("  passband " + juce::String(pass, 3) + " dB, corner " + juce::String(atCorner, 3) + " dB");
            expect (std::abs(pass) < 0.2, "low cut passband " + juce::String(pass, 3) + " dB");
            expect (std::abs(atCorner + 3.01) < 0.2, "low cut at its corner " + juce::String(atCorner, 3) + " dB (want -3.01)");
        }
    }

    // BP24 is normalised to 0 dB at its centre at every resonance (full resonance caps the feedback short of oscillation),
    // and its centre is the cutoff.
    void bandPassCentre()
    {
        constexpr double sr = 48000.0;
        for (float res : { 0.0f, 0.5f, 0.9f, 1.0f })
        {
            beginTest ("BP24 centre gain 0 dB (+/-0.5) at the cutoff, 1 kHz, resonance " + juce::String(res, 1));
            Bp24Filter f;
            const auto h = impulseResponse(f, sr, 32768, 1000.0f, res);
            const double g = toDb(magnitudeAt(h, 1000.0, sr));
            logMessage("  BP24 at its cutoff " + juce::String(g, 3) + " dB");
            expect (std::abs(g) < 0.5, "BP24 centre gain " + juce::String(g, 3) + " dB");
        }
    }

    // The state-variable all-pass, bell and shelves have the RBJ cookbook biquads' magnitude (Q = 0.1 + 9.9 x resonance,
    // +12 dB) that they replaced, at and around the cutoff.
    void svfEqMatchesRbj()
    {
        constexpr double sr = 48000.0;
        struct Case { const char* name; Rbj kind; std::function<std::unique_ptr<FilterAlgorithmBase>()> make; };
        const Case cases[] = {
            { "AP12",      Rbj::allPass,   [] { return std::make_unique<Ap12Filter>(); } },
            { "Peak",      Rbj::peak,      [] { return std::make_unique<PeakFilter>(); } },
            { "LowShelf",  Rbj::lowShelf,  [] { return std::make_unique<LowShelfFilter>(); } },
            { "HighShelf", Rbj::highShelf, [] { return std::make_unique<HighShelfFilter>(); } },
        };
        for (const auto& c : cases)
            for (float res : { 0.05f, 0.3f })
            {
                beginTest (juce::String(c.name) + " magnitude matches RBJ within 0.1 dB (1 kHz, resonance " + juce::String(res, 2) + ")");
                auto f = c.make();
                const auto h = impulseResponse(*f, sr, 16384, 1000.0f, res, 0.25f);
                const double q = 0.1 + 9.9 * (double) res;
                double worst = 0.0;
                for (double hz : { 100.0, 500.0, 900.0, 1000.0, 1100.0, 2000.0, 8000.0 })
                {
                    const double got = toDb(magnitudeAt(h, hz, sr));
                    const double want = toDb(rbjMagnitude(c.kind, 1000.0, q, c.kind == Rbj::allPass ? 0.0 : 12.0, hz, sr));
                    worst = juce::jmax(worst, std::abs(got - want));
                    expect (std::abs(got - want) < 0.1, juce::String(c.name) + " at " + juce::String(hz, 0) + " Hz: "
                            + juce::String(got, 3) + " dB, RBJ " + juce::String(want, 3) + " dB");
                }
                logMessage("  worst difference " + juce::String(worst, 4) + " dB");
            }
    }

    // The trapezoidal one-poles are exactly -3 dB at the cutoff, at low and high settings, and the low-pass nulls at Nyquist.
    void onePoleCutoffExact()
    {
        constexpr double sr = 48000.0;
        for (float fc : { 200.0f, 1000.0f, 10000.0f })
        {
            beginTest ("LP6 / HP6 -3 dB exactly at " + juce::String(fc, 0) + " Hz");
            Lp6Filter lp; Hp6Filter hp;
            const auto hl = impulseResponse(lp, sr, 32768, fc, 0.3f, 0.25f);
            const auto hh = impulseResponse(hp, sr, 32768, fc, 0.3f, 0.25f);
            const double gl = toDb(magnitudeAt(hl, fc, sr)), gh = toDb(magnitudeAt(hh, fc, sr));
            expect (std::abs(gl + 3.0103) < 0.02, "LP6 at its cutoff " + juce::String(gl, 4) + " dB");
            expect (std::abs(gh + 3.0103) < 0.02, "HP6 at its cutoff " + juce::String(gh, 4) + " dB");
            const double nyq = toDb(magnitudeAt(hl, sr * 0.5, sr));
            expect (nyq < -60.0, "LP6 at Nyquist " + juce::String(nyq, 1) + " dB (want a null)");
        }
    }

    // A filter-type change on a running signal crossfades: the output never steps by more than the signals on either side
    // of the switch move by themselves (LP and HP at their cutoff are in opposite phase, so a hard switch jumps by up to
    // twice the level).
    void typeSwitchIsSmooth()
    {
        constexpr double sr = 48000.0;
        constexpr int ns = 500;   // not a multiple of the sine's period, so each switch block lands at another phase
        constexpr double hz = 1000.0;

        // Largest sample-to-sample step of a 1 kHz sine through MultiModeFilter, with the type switched before block `switchAt`.
        auto maxStep = [&](int fromType, int toType, int switchAt)
        {
            MultiModeFilter f; f.prepare(sr, ns, 1);
            f.setType(fromType); f.setCutoff(1000.0f); f.setResonance(0.2f);
            long long pos = 0; float prev = 0.0f, worst = 0.0f;
            for (int b = 0; b < 40; ++b)
            {
                if (b == switchAt) f.setType(toType);
                juce::AudioBuffer<float> buf(1, ns); fillSine(buf, ns, pos, hz, sr, 0.5f);
                f.process(buf, ns, 1);
                // Steps measured once the filter has settled (from block 10), across block boundaries too.
                for (int i = 0; i < ns; ++i)
                {
                    const float y = buf.getSample(0, i);
                    if (b >= 10) worst = juce::jmax(worst, std::abs(y - prev));
                    prev = y;
                }
            }
            return worst;
        };

        for (auto pair : { std::pair<int, int> { 0, 1 }, std::pair<int, int> { 4, 5 } })
        {
            beginTest ("MultiModeFilter: type " + juce::String(pair.first) + " -> " + juce::String(pair.second)
                       + " on a running 1 kHz sine steps no more than either type's own signal");
            const float own = juce::jmax(maxStep(pair.first, pair.first, -1), maxStep(pair.second, pair.second, -1));
            for (int switchAt : { 20, 21, 22 })
            {
                const float step = maxStep(pair.first, pair.second, switchAt);
                logMessage("  switch at block " + juce::String(switchAt) + ": max step " + juce::String(step, 4) + " (own " + juce::String(own, 4) + ")");
                expect (step <= 1.1f * own, "type switch steps by " + juce::String(step, 4) + ", the signals themselves by " + juce::String(own, 4));
            }
        }
    }

    // A stepped cutoff (an envelope or sequencer jumping 200 Hz -> 5 kHz between 1024-sample blocks) glides across the block:
    // the block starts at the old cutoff, ends at the new one, and has far less curvature (click energy) than the same jump
    // applied at once.
    void steppedCutoffGlides()
    {
        constexpr double sr = 48000.0;
        constexpr int ns = 1024;
        constexpr double hz = 100.0;   // below both cutoffs: a smooth signal, so any click stands out in the curvature

        beginTest ("MultiModeFilter LP24: a 200 Hz -> 5 kHz cutoff step glides across the block");

        // Largest second difference of a block, continuing from the two samples before it.
        auto curvature = [](const juce::AudioBuffer<float>& b, float prev2, float prev1)
        {
            float worst = 0.0f;
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const float y = b.getSample(0, i);
                worst = juce::jmax(worst, std::abs(y - 2.0f * prev1 + prev2));
                prev2 = prev1; prev1 = y;
            }
            return worst;
        };

        // Glided: MultiModeFilter; stepped: the bare algorithm, which takes the new cutoff at the first sample.
        MultiModeFilter glided; glided.prepare(sr, ns, 1); glided.setType(4); glided.setResonance(0.5f); glided.setCutoff(200.0f);
        Lp24Filter stepped; stepped.prepare(sr, ns, 1);
        Lp24Filter held;    held.prepare(sr, ns, 1);   // stays at 200 Hz: what the glide's first piece should still sound like
        long long pos = 0;
        juce::AudioBuffer<float> g(1, ns), s(1, ns), h(1, ns);
        for (int b = 0; b < 10; ++b)
        {
            const long long p0 = pos;
            fillSine(g, ns, pos, hz, sr, 0.5f); pos = p0; fillSine(s, ns, pos, hz, sr, 0.5f); pos = p0; fillSine(h, ns, pos, hz, sr, 0.5f);
            glided.process(g, ns, 1); stepped.process(s, ns, 1, 200.0f, 0.5f); held.process(h, ns, 1, 200.0f, 0.5f);
        }
        const float g2 = g.getSample(0, ns - 2), g1 = g.getSample(0, ns - 1), s2 = s.getSample(0, ns - 2), s1 = s.getSample(0, ns - 1);

        // The jump block.
        const long long p0 = pos;
        fillSine(g, ns, pos, hz, sr, 0.5f); pos = p0; fillSine(s, ns, pos, hz, sr, 0.5f); pos = p0; fillSine(h, ns, pos, hz, sr, 0.5f);
        glided.setCutoff(5000.0f);
        glided.process(g, ns, 1); stepped.process(s, ns, 1, 5000.0f, 0.5f); held.process(h, ns, 1, 200.0f, 0.5f);

        const float cg = curvature(g, g2, g1), cs = curvature(s, s2, s1);
        float startDiff = 0.0f, endDiff = 0.0f;
        for (int i = 0; i < 16; ++i) startDiff = juce::jmax(startDiff, std::abs(g.getSample(0, i) - h.getSample(0, i)));
        for (int i = ns - 64; i < ns; ++i) endDiff = juce::jmax(endDiff, std::abs(g.getSample(0, i) - s.getSample(0, i)));
        logMessage("  curvature glided " + juce::String(cg, 6) + ", stepped " + juce::String(cs, 6)
                   + "; start vs held 200 Hz " + juce::String(startDiff, 5) + ", end vs stepped " + juce::String(endDiff, 5));
        expect (cg < 0.25f * cs, "the glided jump is not much smoother than a step: " + juce::String(cg, 6) + " vs " + juce::String(cs, 6));
        expect (startDiff < 0.02f, "the glide does not start at the old cutoff (differs from 200 Hz by " + juce::String(startDiff, 4) + ")");
        expect (endDiff < 0.02f, "the glide does not end at the new cutoff (differs from 5 kHz by " + juce::String(endDiff, 4) + ")");
    }

    // The notches process a block longer than prepared in pieces (no scratch overrun), and the result equals the same signal
    // fed as prepared-size blocks.
    void notchOversizeBlock()
    {
        auto check = [this](FilterAlgorithmBase& a, FilterAlgorithmBase& b, const char* label)
        {
            beginTest (juce::String(label) + ": a block longer than prepared equals prepared-size blocks");
            constexpr int kPrepared = 128, kTotal = 128 * 5 + 37;
            juce::AudioBuffer<float> big(2, kTotal), split(2, kTotal);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < kTotal; ++i)
                {
                    const float x = 0.5f * std::sin(0.03f * (float) i * (float) (ch + 1)) + (i == 3 ? 0.4f : 0.0f);
                    big.setSample(ch, i, x); split.setSample(ch, i, x);
                }
            a.prepare(48000.0, kPrepared, 2); b.prepare(48000.0, kPrepared, 2);
            a.process(big, kTotal, 2, 800.0f, 0.7f);
            for (int start = 0; start < kTotal; start += kPrepared)
            {
                const int n = juce::jmin(kPrepared, kTotal - start);
                juce::AudioBuffer<float> chunk(split.getArrayOfWritePointers(), 2, start, n);
                b.process(chunk, n, 2, 800.0f, 0.7f);
            }
            float maxDiff = 0.0f;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < kTotal; ++i) maxDiff = juce::jmax(maxDiff, std::abs(big.getSample(ch, i) - split.getSample(ch, i)));
            expectLessThan(maxDiff, 1.0e-5f, juce::String(label) + ": the oversize block differs from prepared-size blocks");
        };
        { Notch12Filter a, b; check(a, b, "Notch12Filter"); }
        { Notch24Filter a, b; check(a, b, "Notch24Filter"); }
    }

    // A NaN in the input never leaves a filter type stuck: the block it arrives in comes out finite, and the next block is
    // finite and carries the signal again.
    void nonFiniteInputRecovers()
    {
        constexpr double sr = 48000.0;
        constexpr int ns = 512;
        for (int type = 0; type < MultiModeFilter::kNumFilterAlgos; ++type)
        {
            beginTest ("MultiModeFilter type " + juce::String(type) + ": a NaN input recovers within a block");
            MultiModeFilter f; f.prepare(sr, ns, 2);
            f.setType(type); f.setCutoff(1000.0f); f.setResonance(0.5f);
            long long pos = 0;
            bool nanBlockFinite = true, nextFinite = true;
            float nextRms = 0.0f;
            for (int b = 0; b < 6; ++b)
            {
                juce::AudioBuffer<float> buf(2, ns); fillSine(buf, ns, pos, 300.0, sr, 0.5f);
                if (b == 3) { buf.setSample(0, 100, std::numeric_limits<float>::quiet_NaN()); buf.setSample(1, 100, std::numeric_limits<float>::infinity()); }
                f.process(buf, ns, 2);
                for (int ch = 0; ch < 2; ++ch)
                    for (int i = 0; i < ns; ++i)
                    {
                        const bool fin = std::isfinite(buf.getSample(ch, i));
                        if (b == 3) nanBlockFinite = nanBlockFinite && fin;
                        if (b >= 4) nextFinite = nextFinite && fin;
                    }
                if (b == 4) nextRms = nextFinite ? buf.getRMSLevel(0, 0, ns) : 0.0f;
            }
            expect (nanBlockFinite, "type " + juce::String(type) + ": the block carrying the NaN came out non-finite");
            expect (nextFinite, "type " + juce::String(type) + ": the block after the NaN is still non-finite");
            expect (nextRms > 1.0e-3f, "type " + juce::String(type) + ": silent after the NaN (rms " + juce::String(nextRms, 6) + ")");
        }
    }

    // At full resonance the LP24 self-oscillates, and the saturators hold it at a steady level: driven by a loud sine at
    // its cutoff or by noise, the output stays below 2.0 at any cutoff.
    void selfOscillationBounded()
    {
        constexpr double sr = 48000.0;
        constexpr int ns = 512;
        for (float fc : { 200.0f, 1000.0f, 5000.0f, 12000.0f })
        {
            beginTest ("LP24 at resonance 1, cutoff " + juce::String(fc, 0) + " Hz: self-oscillation stays bounded (< 2.0)");
            float peakSine = 0.0f, peakNoise = 0.0f, ringAfter = 0.0f;
            bool finite = true;
            for (int input = 0; input < 2; ++input)
            {
                MultiModeFilter f; f.prepare(sr, ns, 1); f.setType(4); f.setCutoff(fc); f.setResonance(1.0f);
                juce::Random rng(31);
                long long pos = 0;
                for (int b = 0; b < 200; ++b)   // about two seconds driven, the last tenth of a second silent
                {
                    juce::AudioBuffer<float> buf(1, ns);
                    if (input == 0) fillSine(buf, ns, pos, fc, sr, 0.5f);
                    else for (int i = 0; i < ns; ++i) buf.setSample(0, i, 0.5f * (rng.nextFloat() * 2.0f - 1.0f));
                    if (b >= 190) buf.clear();
                    f.process(buf, ns, 1);
                    for (int i = 0; i < ns; ++i) finite = finite && std::isfinite(buf.getSample(0, i));
                    const float m = buf.getMagnitude(0, ns);
                    (input == 0 ? peakSine : peakNoise) = juce::jmax(input == 0 ? peakSine : peakNoise, m);
                    if (b == 199 && input == 1) ringAfter = m;
                }
            }
            logMessage("  peak with sine " + juce::String(peakSine, 3) + ", with noise " + juce::String(peakNoise, 3)
                       + ", still ringing after input stops " + juce::String(ringAfter, 3));
            expect (finite, "LP24 self-oscillation went non-finite");
            expect (peakSine < 2.0f && peakNoise < 2.0f, "LP24 self-oscillation peak " + juce::String(juce::jmax(peakSine, peakNoise), 3));
        }
    }
};

static FilterResponseTest filterResponseTest;
