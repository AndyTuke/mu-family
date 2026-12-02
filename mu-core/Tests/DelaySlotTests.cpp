// DelaySlot feedback Tone and Ping-Pong: what the repeats sound like, not only that they render.
//
//   - Tone open (20 kHz) leaves the repeats as they were before Tone existed (a reference model of that path).
//   - Tone at 1 kHz darkens every repeat more than the one before it.
//   - Ping-Pong sends an impulse in the left input back left, right, left; Stereo keeps it on its own side.
//   - Switching Ping-Pong mid-signal glides (20 ms), so no output step is larger than the signal's own.
//
// Every render is deterministic (fixed signals, fixed settings, no randomness).

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "Audio/FX/Slots/DelaySlot.h"

namespace
{
    constexpr double kSr       = 48000.0;
    constexpr float  kDelayMs  = 100.0f;
    constexpr int    kD        = 4800;   // kDelayMs at kSr, a whole number of samples so a repeat lands on one sample
    constexpr int    kBlock    = 256;
    constexpr int    kBurst    = 480;    // the test burst, 10 ms

    // A deterministic broadband burst: a sum of sines at unrelated frequencies under a Hann window, so it has energy from
    // a few hundred Hz to well above 10 kHz without a random generator.
    float burstSample(int i, int len)
    {
        if (i < 0 || i >= len) return 0.0f;
        const double win = 0.5 - 0.5 * std::cos(2.0 * juce::MathConstants<double>::pi * (double) i / (double) (len - 1));
        double s = 0.0;
        // Ten partials spread from 400 Hz to 16 kHz, each at the same level.
        for (const double f : { 400.0, 911.0, 1733.0, 2671.0, 3917.0, 5501.0, 7253.0, 9419.0, 12497.0, 15991.0 })
            s += std::sin(2.0 * juce::MathConstants<double>::pi * f * (double) i / kSr);
        return (float) (0.1 * win * s);
    }

    // Prepares a free-time, dirt-free delay with the given feedback, Tone and mode. The settings are made before prepare so
    // reset() starts every glide at its target.
    void setUp(DelaySlot& d, float feedback, float toneHz, bool pingPong)
    {
        d.setTimeMode(DelaySlot::TimeMode::Free);
        d.setDelayMs(kDelayMs);
        d.setFeedback(feedback);
        d.setDirt(0.0f);
        d.setSpread(0.0f);
        d.setTone(toneHz);
        d.setPingPong(pingPong);
        d.prepare(kSr, kBlock);
    }

    // Renders `len` samples of (inL(i), inR(i)) through `d` in kBlock blocks; returns the two output channels.
    template <typename InL, typename InR>
    void render(DelaySlot& d, int len, InL inL, InR inR, std::vector<float>& outL, std::vector<float>& outR)
    {
        outL.assign((size_t) len, 0.0f);
        outR.assign((size_t) len, 0.0f);
        juce::AudioBuffer<float> buf(2, kBlock);
        for (int start = 0; start < len; start += kBlock)
        {
            const int n = juce::jmin(kBlock, len - start);
            buf.setSize(2, n, false, false, true);
            for (int i = 0; i < n; ++i) { buf.setSample(0, i, inL(start + i)); buf.setSample(1, i, inR(start + i)); }
            d.processReturn(buf);
            for (int i = 0; i < n; ++i) { outL[(size_t) (start + i)] = buf.getSample(0, i); outR[(size_t) (start + i)] = buf.getSample(1, i); }
        }
    }

    // The delay's stereo path as it was before Tone and Ping-Pong (no dirt, enabled, fixed settings): the same Hermite read,
    // the same glides and the same 20 Hz DC blocker, with the repeat going straight from Feedback into the loop.
    struct ReferenceDelay
    {
        std::vector<float> lineL, lineR;
        int    writePos = 0, filled = 0;
        double smoothed = 0.0, smoothCoeff = 1.0;
        float  fbSmoothed = 0.0f, paramCoeff = 1.0f, dcCoeff = 1.0f;
        float  dcInL = 0.0f, dcOutL = 0.0f, dcInR = 0.0f, dcOutR = 0.0f;

        ReferenceDelay(int size, double delaySamples, float feedback)
            : lineL((size_t) size, 0.0f), lineR((size_t) size, 0.0f), smoothed(delaySamples), fbSmoothed(feedback)
        {
            smoothCoeff = std::exp(-1.0 / (0.050 * kSr));
            paramCoeff  = (float) std::exp(-1.0 / (0.020 * kSr));
            dcCoeff     = 1.0f - (float) (2.0 * juce::MathConstants<double>::pi * 20.0 / kSr);
        }

        // Hermite cubic read `delaySamples` back (a copy of the slot's reader; taps older than `filled` are silence).
        float read(const std::vector<float>& buf, double delaySamples) const
        {
            const int    size = (int) buf.size();
            const double dd   = juce::jlimit(2.0, (double) (size - 2), delaySamples);
            const int    di   = (int) dd;
            const float  frac = (float) (dd - (double) di);
            if (di - 1 > filled) return 0.0f;
            auto tap = [&](int age) { return age <= filled ? buf[(size_t) ((writePos - age + size) % size)] : 0.0f; };
            const float xm1 = tap(di - 1), x0 = tap(di), x1 = tap(di + 1), x2 = tap(di + 2);
            const float c0 = x0, c1 = 0.5f * (x1 - xm1), c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
            return ((c3 * frac + c2) * frac + c1) * frac + c0;
        }

        // One sample of both lines: returns the delayed pair, writes input plus DC-blocked feedback.
        void tick(float inL, float inR, double target, float fbTarget, float& outL, float& outR)
        {
            smoothed   = smoothCoeff * smoothed + (1.0 - smoothCoeff) * target;
            fbSmoothed = paramCoeff * fbSmoothed + (1.0f - paramCoeff) * fbTarget;
            outL = read(lineL, smoothed);
            outR = read(lineR, smoothed);
            const float fbL = outL * fbSmoothed, fbR = outR * fbSmoothed;
            const float feedL = fbL - dcInL + dcCoeff * dcOutL;  dcInL = fbL;  dcOutL = feedL;
            const float feedR = fbR - dcInR + dcCoeff * dcOutR;  dcInR = fbR;  dcOutR = feedR;
            lineL[(size_t) writePos] = inL + feedL;
            lineR[(size_t) writePos] = inR + feedR;
            if (++writePos >= (int) lineL.size()) writePos = 0;
            if (filled < (int) lineL.size()) ++filled;
        }
    };

    // The energy of x[from, from + len) and of its first difference (a +6 dB/oct tilt that weights the highs).
    void energies(const std::vector<float>& x, int from, int len, double& total, double& high)
    {
        total = high = 0.0;
        for (int i = from; i < from + len; ++i)
        {
            const double v = x[(size_t) i], dv = v - (double) x[(size_t) (i - 1)];
            total += v * v;
            high  += dv * dv;
        }
    }

    // The largest |x| within +/- 2 samples of `at`.
    float peakNear(const std::vector<float>& x, int at)
    {
        float p = 0.0f;
        for (int i = at - 2; i <= at + 2; ++i) p = juce::jmax(p, std::abs(x[(size_t) i]));
        return p;
    }

    // The largest sample-to-sample step of x over [from, to).
    float maxStep(const std::vector<float>& x, int from, int to)
    {
        float m = 0.0f;
        for (int i = juce::jmax(1, from); i < to; ++i) m = juce::jmax(m, std::abs(x[(size_t) i] - x[(size_t) (i - 1)]));
        return m;
    }
}

class DelaySlotToneTest : public juce::UnitTest
{
public:
    DelaySlotToneTest() : juce::UnitTest("DelaySlot: feedback Tone and Ping-Pong", "DSP") {}

    void runTest() override
    {
        beginTest("Tone open (20 kHz) renders the repeats as the path without Tone did (within 2e-7, about 3 float steps at the peak)");
        {
            constexpr int kLen = 48000;   // 1 s: ten repeats
            constexpr float kFb = 0.7f;
            DelaySlot d;
            setUp(d, kFb, 20000.0f, false);
            // Different material on each side, so a cross-feed or a shared state would show.
            auto inL = [](int i) { return burstSample(i, kBurst); };
            auto inR = [](int i) { return -0.5f * burstSample(i - 37, kBurst); };
            std::vector<float> yL, yR;
            render(d, kLen, inL, inR, yL, yR);

            ReferenceDelay ref(juce::jmax(4 * 192000, (int) std::ceil(8.5 * kSr)), (double) (kDelayMs * (float) kSr / 1000.0f), kFb);
            float worst = 0.0f, peak = 0.0f;
            for (int i = 0; i < kLen; ++i)
            {
                float rL = 0.0f, rR = 0.0f;
                ref.tick(inL(i), inR(i), (double) (kDelayMs * (float) kSr / 1000.0f), kFb, rL, rR);
                worst = juce::jmax(worst, std::abs(yL[(size_t) i] - rL), std::abs(yR[(size_t) i] - rR));
                peak  = juce::jmax(peak, std::abs(rL), std::abs(rR));
            }
            logMessage("Tone open vs the reference path: worst difference " + juce::String(worst, 10) + ", peak " + juce::String(peak, 4));
            expect(peak > 0.05f, "precondition: the reference renders repeats (peak " + juce::String(peak, 4) + ")");
            // Not bit-exact: the open Tone still computes t + 1 * (x - t) and glides its coefficient, a float rounding step or two
            // (measured 9.7e-8 at a 0.55 peak, Debug build 1504); a real Tone or cross-feed change is orders of magnitude larger.
            expect(worst <= 2.0e-7f, "Tone open changed the repeats: worst difference " + juce::String(worst, 10));
        }

        beginTest("Tone 1 kHz darkens each repeat more than the last; Tone open keeps their colour");
        {
            constexpr int kLen = 4 * kD + kBurst + 16;
            // The high-frequency share (first-difference energy over energy) of repeats 1 to 3, each a burst-long window at k * D.
            auto highShares = [&](float toneHz)
            {
                DelaySlot d;
                setUp(d, 0.9f, toneHz, false);
                auto in = [](int i) { return burstSample(i, kBurst); };
                std::vector<float> yL, yR;
                render(d, kLen, in, in, yL, yR);
                std::vector<double> shares;
                // Measure each repeat's window: the first repeat is the line's raw input, each later one has passed Tone once more.
                for (int k = 1; k <= 3; ++k)
                {
                    double total = 0.0, high = 0.0;
                    energies(yL, k * kD, kBurst + 8, total, high);
                    shares.push_back(total > 1.0e-12 ? high / total : 0.0);
                }
                return shares;
            };
            const auto dark = highShares(1000.0f), open = highShares(20000.0f);
            logMessage("high share of repeats 1..3, Tone 1 kHz: " + juce::String(dark[0], 5) + " " + juce::String(dark[1], 5) + " " + juce::String(dark[2], 5)
                       + "; Tone open: " + juce::String(open[0], 5) + " " + juce::String(open[1], 5) + " " + juce::String(open[2], 5));
            expect(dark[0] > 0.0 && dark[1] < 0.5 * dark[0], "Tone 1 kHz: repeat 2 is not darker than repeat 1");
            expect(dark[2] < 0.8 * dark[1], "Tone 1 kHz: repeat 3 is not darker than repeat 2");
            // Control: open, the share holds within 5 % from repeat to repeat (only the 20 Hz DC blocker acts on the loop).
            expect(std::abs(open[1] - open[0]) < 0.05 * open[0] && std::abs(open[2] - open[0]) < 0.05 * open[0],
                   "Tone open changed the colour of the repeats");
        }

        beginTest("Ping-Pong: an impulse on the left comes back left, right, left; Stereo keeps it on the left");
        {
            constexpr int kLen = 3 * kD + 64;
            auto impulse = [](int i) { return i == 0 ? 1.0f : 0.0f; };
            auto silence = [](int) { return 0.0f; };
            std::vector<float> yL, yR;

            DelaySlot pp;
            setUp(pp, 0.7f, 20000.0f, true);
            render(pp, kLen, impulse, silence, yL, yR);
            // Each repeat k * D must sit on one side, at least 20 dB above the other.
            const bool expectLeft[3] = { true, false, true };
            for (int k = 1; k <= 3; ++k)
            {
                const float l = peakNear(yL, k * kD), r = peakNear(yR, k * kD);
                const float on = expectLeft[k - 1] ? l : r, off = expectLeft[k - 1] ? r : l;
                logMessage("ping-pong repeat " + juce::String(k) + ": L " + juce::String(l, 5) + ", R " + juce::String(r, 5));
                expect(on > 0.05f && off < 0.1f * on, "ping-pong repeat " + juce::String(k) + " is not on the "
                       + (expectLeft[k - 1] ? "left" : "right") + " (L " + juce::String(l, 5) + ", R " + juce::String(r, 5) + ")");
            }

            DelaySlot st;
            setUp(st, 0.7f, 20000.0f, false);
            render(st, kLen, impulse, silence, yL, yR);
            float rightPeak = 0.0f;
            for (const float s : yR) rightPeak = juce::jmax(rightPeak, std::abs(s));
            for (int k = 1; k <= 3; ++k)
                expect(peakNear(yL, k * kD) > 0.05f, "stereo repeat " + juce::String(k) + " is missing on the left");
            expect(rightPeak < 1.0e-6f, "stereo mode leaked the left impulse to the right (peak " + juce::String(rightPeak, 8) + ")");
        }

        beginTest("switching Ping-Pong on and off mid-signal glides: no output step larger than the signal's own");
        {
            // A 220 Hz sine in the left only: in Stereo the right line is silent, in Ping-Pong it carries the left's feedback, so
            // an unglided switch would jump the right line by roughly the feedback level (~0.5) in one sample.
            constexpr int kSwitchOn = 48 * kBlock * 4, kSwitchOff = 2 * kSwitchOn, kLen = 3 * kSwitchOn;   // block-aligned, about 1 s apart
            DelaySlot d;
            setUp(d, 0.5f, 20000.0f, false);
            auto sine = [](int i) { return 0.5f * (float) std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * (double) i / kSr); };
            std::vector<float> outL((size_t) kLen), outR((size_t) kLen);
            juce::AudioBuffer<float> buf(2, kBlock);
            // Render block by block, flipping the mode at the two block-aligned switch points.
            for (int start = 0; start < kLen; start += kBlock)
            {
                if (start == kSwitchOn)  d.setPingPong(true);
                if (start == kSwitchOff) d.setPingPong(false);
                for (int i = 0; i < kBlock; ++i) { buf.setSample(0, i, sine(start + i)); buf.setSample(1, i, 0.0f); }
                d.processReturn(buf);
                for (int i = 0; i < kBlock; ++i) { outL[(size_t) (start + i)] = buf.getSample(0, i); outR[(size_t) (start + i)] = buf.getSample(1, i); }
            }
            // The steady stereo signal's largest step sets the bound; a sine of the output's level steps by at most that much.
            const float steady = maxStep(outL, kSwitchOn - 24000, kSwitchOn);
            const float bound  = 1.25f * steady;
            const float afterOn  = juce::jmax(maxStep(outL, kSwitchOn, kSwitchOff), maxStep(outR, kSwitchOn, kSwitchOff));
            const float afterOff = juce::jmax(maxStep(outL, kSwitchOff, kLen),      maxStep(outR, kSwitchOff, kLen));
            float rightAfterOn = 0.0f;
            for (int i = kSwitchOn + kD + 4800; i < kSwitchOff; ++i) rightAfterOn = juce::jmax(rightAfterOn, std::abs(outR[(size_t) i]));
            logMessage("ping-pong switch: steady step " + juce::String(steady, 5) + ", after on " + juce::String(afterOn, 5)
                       + ", after off " + juce::String(afterOff, 5) + ", right level in ping-pong " + juce::String(rightAfterOn, 4));
            expect(steady > 0.01f, "precondition: the stereo delay renders the sine");
            expect(rightAfterOn > 0.1f, "precondition: Ping-Pong put the feedback on the right");
            expect(afterOn  <= bound, "switching Ping-Pong on stepped the output by " + juce::String(afterOn, 5) + " (bound " + juce::String(bound, 5) + ")");
            expect(afterOff <= bound, "switching Ping-Pong off stepped the output by " + juce::String(afterOff, 5) + " (bound " + juce::String(bound, 5) + ")");
        }
    }
};

static DelaySlotToneTest delaySlotToneTest;
