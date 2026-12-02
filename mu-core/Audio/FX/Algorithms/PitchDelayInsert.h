#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include "Audio/FX/Algorithms/ModDelayLine.h"
#include <cmath>
#include <vector>

// insertAlgo = 20. Pitch-shifting delay: a delay line whose output passes through a pitch shifter before it is heard and
// before it is fed back, so every repeat is shifted again (+7 gives a rising fifth cascade, -12 falling octaves, and so on).
//   - Pitch     -12..+12 semitones.
//   - Time      20 ms..1 s between repeats. With the insert's Sync on it is 1..16 sixteenth notes of the tempo instead
//               (the knob's range in sixteen equal steps). It is glided, not jumped.
//   - Feedback  0..95 %; the fed-back signal (not the dry input) passes through tanh so the loop cannot run away.
//   - Mix       dry/wet crossfade.
// The shifter is the classic two-head delay-line pitch shifter: two read heads half a window apart sweep through a short
// buffer at a speed that changes the playback rate, each faded in and out with a Hann window so the jump back is inaudible.
// The heads add half a window (30 ms) of delay on average, so the line is read that much earlier and a repeat lands on Time
// (Time under 30 ms is 30 ms). At 0 semitones the shifter is crossfaded out for a plain read of the line: frozen heads would
// sum two taps 30 ms apart, a comb on every repeat.
class PitchDelayInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    void prepare(double sampleRate, int) override
    {
        sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        // 4 s (16 sixteenths at 60 bpm) plus the interpolator's taps, per channel, in the lent block when there is one.
        const size_t each = mu_audio::ModDelayLine::floatsNeeded(sr, kLineSeconds);
        for (size_t c = 0; c < 2; ++c)
            line[c].prepare(sr, kLineSeconds, lent.size() >= 2 * each ? juce::Span<float>(lent.data() + c * each, each) : juce::Span<float>());
        winSamples = juce::jmax(64, (int) (0.06 * sr));
        for (auto& s : shifter) s.prepare(winSamples);
        fb.reset(sr, 0.02);
        mix.reset(sr, 0.02);
        plain.reset(sr, 0.02);
        reset();
    }

    size_t sharedMemoryNeeded(double sampleRate) const override
    {
        return 2 * mu_audio::ModDelayLine::floatsNeeded(sampleRate > 0.0 ? sampleRate : 44100.0, kLineSeconds);
    }
    void useSharedMemory(juce::Span<float> memory) override { lent = memory; }

    void reset() override
    {
        for (auto& l : line) l.clear();
        for (auto& s : shifter) s.clear();
        started = false;
        fb.setCurrentAndTargetValue(0.0f);
        mix.setCurrentAndTargetValue(0.0f);
        plain.setCurrentAndTargetValue(0.0f);
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& /*grOut*/) override
    {
        if (! line[0].ready()) return;
        const int nChState = juce::jmin(nCh, 2);
        // Slot 0 = Pitch -12..12 st, 1 = Time 20..1000 ms (log), 2 = Feedback 0..95 %, 3 = Mix 0..100 %.
        const float semis  = juce::jlimit(-12.0f, 12.0f, insertSlot(p, 0));
        const float timeMs = juce::jlimit(20.0f, 1000.0f, insertSlot(p, 1));
        const float fbAmt  = juce::jlimit(0.0f, 0.95f, insertSlot(p, 2) * 0.01f);
        const float mixAmt = juce::jlimit(0.0f, 1.0f, insertSlot(p, 3) * 0.01f);
        const float ratio  = std::exp2(semis / 12.0f);

        float target = timeMs * 0.001f * (float) sr;
        if (p.insertSync)
        {
            const int n = mu_ui::insertSyncStepFromNorm(p.insertParam[1]);
            target = juce::jmin((float) (n * mu_ui::insertSixteenthSeconds(tempoBpm) * sr), (float) (line[0].capacity() - 8));
        }
        const float plainTarget = semis == 0.0f ? 1.0f : 0.0f;
        if (! started)
        {
            timeSmoothed = target; started = true;
            fb.setCurrentAndTargetValue(fbAmt); mix.setCurrentAndTargetValue(mixAmt); plain.setCurrentAndTargetValue(plainTarget);
        }
        fb.setTargetValue(fbAmt);
        mix.setTargetValue(mixAmt);
        plain.setTargetValue(plainTarget);
        const double glide = 1.0 - std::exp(-1.0 / (0.08 * sr));
        const double headOffset = 0.5 * (double) winSamples;   // the heads' mean delay

        auto chans = buf.getArrayOfWritePointers();
        for (int i = 0; i < ns; ++i)
        {
            timeSmoothed += (target - timeSmoothed) * glide;
            const float f = fb.getNextValue();
            const float m = mix.getNextValue();
            const float pl = plain.getNextValue();
            const float shiftRead = (float) juce::jmax(2.0, timeSmoothed - headOffset);
            const float plainRead = (float) juce::jmax(2.0 + headOffset, timeSmoothed);
            // Fully plain (0 st, settled): the shifter restarts from its centred phase, so leaving 0 st starts from a clean head.
            if (pl >= 1.0f) for (auto& sh : shifter) sh.centre();
            for (int ch = 0; ch < nChState; ++ch)
            {
                const float in = chans[ch][i];
                // The shifter always runs (centred while plain), so its buffer is current when Pitch leaves 0 st: skipping it
                // left stale audio there, which faded back in.
                float wet = shifter[ch].process(line[ch].read(shiftRead), ratio);
                if (pl > 0.0f) wet += (line[ch].read(plainRead) - wet) * pl;
                line[ch].push(in + std::tanh(wet * f));
                chans[ch][i] = in * (1.0f - m) + wet * m;
            }
        }
    }

private:
    // Two-head pitch shifter on a short circular buffer.
    struct Shifter
    {
        void prepare(int window)
        {
            win = window;
            buf.assign((size_t) (win * 2 + 8), 0.0f);
            clear();
        }
        void clear() { std::fill(buf.begin(), buf.end(), 0.0f); write = 0; phase = 0.0f; }
        // Puts the heads back to the start (one head at half a window, full weight) without clearing the buffer.
        void centre() noexcept { phase = 0.0f; }

        float process(float x, float ratio) noexcept
        {
            const int size = (int) buf.size();
            buf[(size_t) write] = x;
            // Each head's delay sweeps 0..win; its speed (1 - ratio) samples per sample is what shifts the pitch.
            const float p1 = phase, p2 = phase + 0.5f >= 1.0f ? phase - 0.5f : phase + 0.5f;
            // The heads are half a cycle apart, so their Hann weights sum to 1: one sin serves both.
            const float h1 = hann(p1);
            const float y = tap(p1 * (float) win, size) * h1 + tap(p2 * (float) win, size) * (1.0f - h1);
            phase += (1.0f - ratio) / (float) win;
            if (phase >= 1.0f) phase -= 1.0f;
            if (phase < 0.0f)  phase += 1.0f;
            if (++write >= size) write = 0;
            return y;
        }

    private:
        static float hann(float ph) noexcept { const float s = std::sin(juce::MathConstants<float>::pi * ph); return s * s; }
        float tap(float delay, int size) const noexcept   // linear interpolation
        {
            float rp = (float) write - delay;
            while (rp < 0.0f) rp += (float) size;
            // A tiny negative position plus the size rounds to exactly the size in float: wrap again, and never leave the buffer
            // (a NaN position, from a NaN pitch ratio, also falls back to the start).
            while (rp >= (float) size) rp -= (float) size;
            if (! (rp >= 0.0f && rp < (float) size)) rp = 0.0f;
            const int i0 = juce::jmin((int) rp, size - 1);
            const float fr = rp - (float) i0;
            const int i1 = i0 + 1 >= size ? 0 : i0 + 1;
            return buf[(size_t) i0] * (1.0f - fr) + buf[(size_t) i1] * fr;
        }
        std::vector<float> buf;
        int   win = 64, write = 0;
        float phase = 0.0f;
    };

    double sr = 44100.0;
    int    winSamples = 2048;
    static constexpr double kLineSeconds = 4.25;
    juce::Span<float>      lent;   // the InsertProcessor's shared delay memory, when it lends some
    mu_audio::ModDelayLine line[2];
    Shifter shifter[2];
    double timeSmoothed = 0.0;   // double: a float glide stalled short of a long target
    bool   started = false;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> fb, mix;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> plain;   // 1 = the shifter crossfaded out (0 st)
};
