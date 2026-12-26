#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include "Audio/MultiModeFilter.h"          // mu-core: drive valve + final filter
#include "Audio/FX/Slots/ReverbSlot.h"      // mu-core: Signalsmith dark reverb
#include <algorithm>
#include <cmath>

// RumbleEngine — a classic techno "rumble": takes the Kick's audio as input and runs it,
// in order, through:
//   0. input low-pass — a plain 12 dB LP (no resonance) on the feed, before anything else; fully open (20 kHz) = bypassed
//   1. input drive   — the same valve saturation MultiModeFilter applies on its input
//   2. delay taps    — 1/16, 2/16, 3/16 of the beat-grid (tempo-synced), each with a level; the Feedback knob sends the
//                      final output (after the filter, so the envelope and the filter shape the repeats) back into the
//                      delay line's input, one block late; the Feedback Filter knob shapes that fed-back signal (centre: none,
//                      left: low-pass so the repeats darken, right: high-pass so they thin out)
//   3. dark reverb   — Signalsmith reverb (size param) into a low-pass (darkness)
//   4. bar envelope  — a per-bar volume shape from a drawable smooth curve (the shared
//                      LFOEditor), evaluated per block by its Track and pushed via
//                      setBarEnvLevel(); loops once per bar
//   5. filter        — a final multimode filter (cutoff + resonance)
// Stereo in/out; the feed is its source track's block, which its Track reads as a render peer.
//
// The whole signal chain + params are wired and audible; the bar-volume envelope is live
// (drawable curve, persisted in state, evaluated under a try-lock). The reverb tone + the
// block-rate envelope are still basic — fine for the current framework. Allocation-free in render().
namespace mu_on
{

class RumbleEngine
{
public:
    void prepare(double sr, int maxBlock)
    {
        sampleRate   = sr > 0.0 ? sr : 44100.0;
        maxBlockSize = juce::jmax(1, maxBlock);

        // Delay line long enough for 3/16 at the slowest tempo (20 BPM) with headroom.
        const int maxDelay = (int) std::ceil(sampleRate * (60.0 / 20.0) * 1.0);   // ~1 beat @ 20 BPM
        delayBuf.setSize(2, juce::jmax(1, maxDelay));
        delayBuf.clear();
        fbRing.setSize(2, juce::jmax(1, maxDelay));
        fbRing.clear();
        writePos = 0;
        validSpan = 0;
        ringAhead = 0;
        dirty = false;
        tailLeft = 0;

        inLp.prepare(sampleRate, maxBlockSize, 2);
        inLp.setType(0);          // LP12 on the incoming feed
        inLp.setResonance(0.0f);  // no resonance: a plain tone control
        filter.prepare(sampleRate, maxBlockSize, 2);
        filter.setType(0);   // LP12 final filter
        revLp.prepare(sampleRate, maxBlockSize, 2);
        revLp.setType(0);    // LP12 darkening the reverb

        reverb.prepare(sampleRate, maxBlockSize);
        reverb.setEnabled(true);
        reverb.setLevel(1.0f);
        reverb.setParam("damp", 0.7f);   // dark by default
        // The Rumble owns its own ReverbSlot (no Decay knob reaches it): keep its tail at the RT60 it had before
        // the slot read decay as RT60 (1.8 s; 0.6f * 3.0f is exact, so the old rt20 of 0.6 s is reproduced bit for bit).
        reverb.setParam("decay", 0.6f * 3.0f);

        drvNow.reset(sampleRate, 0.010);   // Drive changes the level most: twice as slow as the rest
        for (auto* g : { &lvlNow[0], &lvlNow[1], &lvlNow[2], &mixNow, &fbNow, &fbRead }) g->reset(sampleRate, 0.005);
        settled = false;
        scratch.setSize(2, maxBlockSize);
        revWet.setSize(2, maxBlockSize);
    }

    // Per-block params. `bpm` drives the tempo-synced delay taps; `revMix` is the reverb
    // dry/wet blend (0 = dry, 1 = fully wet).
    void setParams(double bpm_, float drive, float d1, float d2, float d3,
                   float revSize, float revMix_, float revLpHz, float cutHz, float res,
                   float inLpHz = kInLpOpen, float feedback = 0.0f, float fbFilter = 0.0f) noexcept
    {
        // The ring is only written while Feedback is on, so when it turns on from off, start from silence rather than the stale
        // audio the ring held when it was last active.
        const float newFb = juce::jlimit(0.0f, 1.0f, feedback) * kMaxFeedback;
        if (fbAmt <= 0.0f && newFb > 0.0f)
        {
            clearRingAhead();
            for (auto& z : fbFilterState) z[0] = z[1] = 0.0f;
        }
        fbAmt = newFb;
        setFeedbackFilter(fbFilter);
        inLpCut = juce::jlimit(20.0f, kInLpOpen, inLpHz);
        inLp.setCutoff(inLpCut);
        bpm    = bpm_ > 0.0 ? bpm_ : 120.0;
        drv    = juce::jlimit(0.0f, 1.0f, drive);
        lvl1   = juce::jlimit(0.0f, 1.0f, d1);
        lvl2   = juce::jlimit(0.0f, 1.0f, d2);
        lvl3   = juce::jlimit(0.0f, 1.0f, d3);
        revMix = juce::jlimit(0.0f, 1.0f, revMix_);
        reverb.setParam("size", juce::jlimit(0.0f, 1.0f, revSize));
        revLp.setCutoff(juce::jlimit(200.0f, 18000.0f, revLpHz));
        filter.setCutoff(juce::jlimit(20.0f, 20000.0f, cutHz));
        filter.setResonance(juce::jlimit(0.0f, 1.0f, res));
    }

    // Per-block bar-volume level (0..1), evaluated from the drawable bar envelope by the
    // caller (its Track) at the current bar phase.
    void setBarEnvLevel(float v) noexcept { envLevel = juce::jlimit(0.0f, 1.0f, v); envCurve = nullptr; }
    // The envelope inside the next block: its level at the end of each kEnvPiece samples (`levels` must outlive the render).
    static constexpr int kEnvPiece = 32;
    void setBarEnvCurve(const float* levels) noexcept { envCurve = levels; }

    // Silence the engine: delay line, filters and reverb tail (transport stop, a slot changing hands).
    // Costs nothing when the engine has not rendered since its last reset, so the processor can call
    // it for every slot on a transport stop without clearing ~1 MB per idle slot.
    void reset() noexcept
    {
        if (! dirty) return;
        clearState();
        dirty = false;
        tailLeft = 0;
    }

    // Add the rumble produced from the kick feed `in` into `out` (both stereo, n samples).
    // `inputIsSilence` marks a feed that is not a real source: once the delay taps and the reverb
    // have had time to die away, the whole chain is skipped until a real feed returns.
    void render(const juce::AudioBuffer<float>& in, juce::AudioBuffer<float>& out, int n, bool inputIsSilence = false)
    {
        const int ch = juce::jmin(2, juce::jmin(out.getNumChannels(), in.getNumChannels()));
        if (ch <= 0 || n <= 0) return;
        jassert(n <= maxBlockSize);   // the driver chunks to the prepared size; anything beyond it would be dropped silently
        const int ns = juce::jmin(n, maxBlockSize);

        // Tail bookkeeping: a real feed keeps the tail budget full; silence spends it, and the
        // engine goes idle (state cleared once) when it is gone.
        if (! inputIsSilence)
            tailLeft = tailSamples();
        else
        {
            if (tailLeft <= 0) return;
            tailLeft -= ns;
            if (tailLeft <= 0)
            {
                clearState();
                dirty = false;
                return;
            }
        }
        dirty = true;

        const float fbGain = fbAmt / juce::jmax(1.0f, lvl1 + lvl2 + lvl3);
        glideTo(drvNow, drv);
        glideTo(lvlNow[0], lvl1); glideTo(lvlNow[1], lvl2); glideTo(lvlNow[2], lvl3);
        glideTo(mixNow, revMix);
        glideTo(fbNow, fbGain);
        glideTo(fbRead, fbGain > 0.0f ? 1.0f : 0.0f);
        settled = true;

        // Phase 0: the feed into the working buffer, low-passed first when the input LP is not fully open.
        for (int c = 0; c < ch; ++c)
            scratch.copyFrom(c, 0, in, c, 0, ns);
        if (inLpCut < kInLpOpen)
        {
            juce::AudioBuffer<float> feed(scratch.getArrayOfWritePointers(), ch, 0, ns);
            inLp.process(feed, ns, ch);
        }

        // 1. Input drive (MultiModeFilter valve: 1+drv²·5 pre-gain, asymmetric soft-clip, √makeup).
        // Even no drive bends the wave, so the first 2 % of the knob crossfades from the clean feed.
        if (drvNow.isSmoothing() || drv > 0.0001f)
            for (int i = 0; i < ns; ++i)
            {
                const float d = drvNow.getNextValue();
                const float pre = 1.0f + d * d * 5.0f, inv = 1.0f / std::sqrt(pre), blend = juce::jmin(1.0f, d * 50.0f);
                for (int c = 0; c < ch; ++c)
                {
                    float& s = scratch.getWritePointer(c)[i];
                    const float y = s * pre, bent = (y >= 0.0f ? std::tanh(y) : y / (1.0f - y)) * inv;
                    s = blend >= 1.0f ? bent : s + (bent - s) * blend;
                }
            }

        // 2. Delay taps at 1/16, 2/16, 3/16 of a beat (tempo-synced), each with a level.
        const double spb = sampleRate * 60.0 / bpm;   // samples per beat
        const int cap = delayBuf.getNumSamples();
        const int t1 = juce::jlimit(1, cap - 1, (int) std::lround(spb * 0.25));
        const int t2 = juce::jlimit(1, cap - 1, (int) std::lround(spb * 0.50));
        const int t3 = juce::jlimit(1, cap - 1, (int) std::lround(spb * 0.75));
        // A tempo change crossfades from the old taps to the new ones; one arriving during a fade waits for its end.
        if (tapNow[0] == 0) { tapNow[0] = tapNext[0] = t1; tapNow[1] = tapNext[1] = t2; tapNow[2] = tapNext[2] = t3; }
        const int tapFadeLen = juce::jmax(1, (int) (0.010 * sampleRate));
        if (tapFade == 0 && (t1 != tapNow[0] || t2 != tapNow[1] || t3 != tapNow[2]))
        {
            tapNext[0] = t1; tapNext[1] = t2; tapNext[2] = t3;
            tapFade = tapFadeLen;
        }

        // Feedback: the final output re-enters the delay line a whole number of 1/16 notes later (fbRing holds it, indexed in
        // delay-line time, until then), so each round trip lands on the tempo grid whatever the block size. The lag is at
        // least one block, so the loop is never zero-delay. Its gain is held under 1 even with all three taps up (the taps
        // add), and tanh bounds the fed-back term, so the loop cannot run away however the filter and reverb colour it.
        const int blockStart = writePos;

        // validSpan: samples written since the last clear; a tap reaching further back reads silence (clearState never wipes the line).
        int wp = writePos;
        int valid = validSpan;
        for (int i = 0; i < ns; ++i)
        {
            if (valid < cap) ++valid;
            const float l1 = lvlNow[0].getNextValue(), l2 = lvlNow[1].getNextValue(), l3 = lvlNow[2].getNextValue();
            const float back = fbRead.getNextValue();
            for (int c = 0; c < ch; ++c)
            {
                float* dl = delayBuf.getWritePointer(c);
                float* s  = scratch.getWritePointer(c);
                if (back > 0.0f)
                {
                    float& due = fbRing.getWritePointer(c)[wp];
                    dl[wp] = s[i] + std::tanh(due) * back;
                    due = 0.0f;   // consumed: the slot is free for a later write
                }
                else
                {
                    dl[wp] = s[i];
                    fbRing.getWritePointer(c)[wp] = 0.0f;   // passed: keeps every pending entry inside the ring's ahead window
                }
                auto tap = [&](int d) { if (d >= valid) return 0.0f; int r = wp - d; if (r < 0) r += cap; return dl[r]; };
                float taps = tap(tapNow[0]) * l1 + tap(tapNow[1]) * l2 + tap(tapNow[2]) * l3;
                if (tapFade > 0)
                {
                    const float next = tap(tapNext[0]) * l1 + tap(tapNext[1]) * l2 + tap(tapNext[2]) * l3;
                    taps = next + (taps - next) * (float) tapFade / (float) tapFadeLen;
                }
                s[i] += taps;
            }
            if (tapFade > 0 && --tapFade == 0)
                for (int k = 0; k < 3; ++k) tapNow[k] = tapNext[k];
            if (++wp >= cap) wp = 0;
        }
        writePos = wp;
        validSpan = valid;

        // n-sample views so the heavy stages process exactly this block.
        juce::AudioBuffer<float> work(scratch.getArrayOfWritePointers(), ch, 0, ns);

        // 3. Dark reverb with a dry/wet mix: reverb the dry into a wet buffer, darken it with
        //    the low-pass, then blend dry↔wet by revMix.
        if (mixNow.isSmoothing() || revMix > 0.0f)
        {
            reverbRunning = true;
            for (int c = 0; c < ch; ++c)
                revWet.copyFrom(c, 0, work, c, 0, ns);
            juce::AudioBuffer<float> wet(revWet.getArrayOfWritePointers(), ch, 0, ns);
            reverb.processReturn(wet);     // wet-only
            revLp.process(wet, ns, ch);    // darken the wet tail
            for (int i = 0; i < ns; ++i)
            {
                const float m = mixNow.getNextValue();
                for (int c = 0; c < ch; ++c)
                {
                    float& d = work.getWritePointer(c)[i];
                    d = d * (1.0f - m) + wet.getReadPointer(c)[i] * m;
                }
            }
        }
        else if (reverbRunning)   // Mix at 0: the tail is let go, not kept to come back when Mix goes up again
        {
            reverb.reset();
            revLp.reset();
            reverbRunning = false;
        }

        // 4. Bar-volume envelope — the level evaluated from the drawable bar shape this block.
        // Ramped piece by piece and held to a full swing in 5 ms, so a drawn cliff is steep but not a click.
        if (! envSettled) { envNow = envLevel; envSettled = true; }
        const float maxStep = (float) kEnvPiece / (0.005f * (float) sampleRate);
        for (int pos = 0, k = 0; pos < ns; pos += kEnvPiece, ++k)
        {
            const float want = envCurve != nullptr ? envCurve[k] : envLevel;
            const float next = envNow + juce::jlimit(-maxStep, maxStep, want - envNow);
            if (envNow != 1.0f || next != 1.0f)
                work.applyGainRamp(pos, juce::jmin(kEnvPiece, ns - pos), envNow, next);
            envNow = next;
        }
        envCurve = nullptr;

        // 5. Final filter → add the rumble to the channel output.
        filter.process(work, ns, ch);
        for (int c = 0; c < ch; ++c)
            out.addFrom(c, 0, work, c, 0, ns);

        // Schedule this block's final output to re-enter the delay line fbLag samples on: the smallest whole number of
        // 1/16 notes that is at least one block, so it always lands in a block not yet processed.
        if (fbNow.isSmoothing() || fbGain > 0.0f)
        {
            const int sixteenth = juce::jmax(1, t1);
            const int fbLag = juce::jmin(cap - ns, sixteenth * ((maxBlockSize + sixteenth - 1) / sixteenth));
            int pos = blockStart + fbLag; if (pos >= cap) pos -= cap;
            for (int i = 0; i < ns; ++i)
            {
                const float g = fbNow.getNextValue();
                for (int c = 0; c < ch; ++c) fbRing.getWritePointer(c)[pos] += shapeFeedback(c, work.getReadPointer(c)[i]) * g;
                if (++pos >= cap) pos = 0;
            }
            ringAhead = juce::jmax(ringAhead, fbLag);   // this block's entries end fbLag samples past the write head
        }
    }

private:
    using Glide = juce::SmoothedValue<float>;
    // Knobs glide over 5 ms, except into the first block after silence.
    void glideTo(Glide& g, float v) noexcept { if (settled) g.setTargetValue(v); else g.setCurrentAndTargetValue(v); }

    // The Feedback Filter: -1..1, 0 = none. Below 0 a two-stage (12 dB) low-pass from 18 kHz down to 150 Hz; above 0 a two-stage
    // high-pass from 20 Hz up to 3 kHz. A small dead zone at the centre switches the filter off exactly.
    void setFeedbackFilter(float v) noexcept
    {
        v = juce::jlimit(-1.0f, 1.0f, v);
        const float amount = std::abs(v);
        fbFilterMode = amount < 0.02f ? 0 : (v < 0.0f ? -1 : 1);
        if (fbFilterMode == 0) return;
        const float hz = fbFilterMode < 0 ? 18000.0f * std::pow(150.0f / 18000.0f, amount)
                                          : 20.0f * std::pow(3000.0f / 20.0f, amount);
        fbFilterCoef = 1.0f - std::exp(-juce::MathConstants<float>::twoPi * hz / (float) sampleRate);
    }
    float shapeFeedback(int ch, float x) noexcept
    {
        if (fbFilterMode == 0) return x;
        auto& z = fbFilterState[juce::jmin(ch, 1)];
        z[0] += (x - z[0]) * fbFilterCoef;     // first one-pole low-pass
        z[1] += (z[0] - z[1]) * fbFilterCoef;  // second
        return fbFilterMode < 0 ? z[1] : x - z[1];   // high-pass = what the two poles let go of (the low part taken away)
    }

    // Silence the delay line without wiping it (a few MB at high rates, too much for the audio thread): the taps stop
    // reading behind the write head (validSpan), and only the fed-back entries still pending ahead of it are zeroed.
    void clearState() noexcept
    {
        clearRingAhead();
        envSettled = settled = reverbRunning = false;
        tapNow[0] = tapFade = 0;
        validSpan = 0;
        for (auto& z : fbFilterState) z[0] = z[1] = 0.0f;
        inLp.reset();
        filter.reset();
        revLp.reset();
        reverb.reset();
    }

    // How long after the feed stops the delay taps (up to 3/16 of a bar at the slowest tempo) and the
    // reverb tail can still be audible; a generous fixed bound.
    int tailSamples() const noexcept { return (int) (sampleRate * 8.0); }

    static constexpr float kInLpOpen = 20000.0f;   // the input LP's top: at or above it the filter is skipped
    static constexpr float kMaxFeedback = 0.95f;   // the Feedback knob's full travel

    MultiModeFilter inLp, filter, revLp;
    ReverbSlot      reverb;
    // Zero the feedback ring's pending window [writePos, writePos + ringAhead): every other slot was zeroed as the head passed it.
    void clearRingAhead() noexcept
    {
        const int cap = fbRing.getNumSamples();
        const int len = juce::jmin(cap, ringAhead);
        const int first = juce::jmin(len, cap - writePos);
        for (int c = 0; c < fbRing.getNumChannels(); ++c)
        {
            float* ring = fbRing.getWritePointer(c);
            std::fill(ring + writePos, ring + writePos + first, 0.0f);
            std::fill(ring, ring + (len - first), 0.0f);
        }
        ringAhead = 0;
    }

    juce::AudioBuffer<float> delayBuf, scratch, revWet, fbRing;   // fbRing: fed-back output waiting to re-enter delayBuf, indexed in delay-line time

    double sampleRate = 44100.0, bpm = 120.0;
    int    maxBlockSize = 512, writePos = 0, tailLeft = 0;
    int    validSpan = 0;   // delay-line samples written since the last clear, capped at its length (older ones read as silence)
    int    ringAhead = 0;   // how far past the write head the feedback ring may hold pending entries
    bool   dirty = false;   // rendered since the last reset
    float  inLpCut = kInLpOpen;
    float  fbAmt = 0.0f, fbFilterCoef = 0.0f, fbFilterState[2][2] = {};
    int    fbFilterMode = 0;   // -1 low-pass, 0 none, 1 high-pass
    float  drv = 0.0f, lvl1 = 0.0f, lvl2 = 0.0f, lvl3 = 0.0f, revMix = 0.5f, envLevel = 1.0f, envNow = 1.0f;
    Glide  drvNow, lvlNow[3], mixNow, fbNow, fbRead;
    bool   settled = false, reverbRunning = false;
    int    tapNow[3] = {}, tapNext[3] = {}, tapFade = 0;   // tapNow[0] == 0: take the next tempo as it is
    const float* envCurve = nullptr;   // this block's envelope levels, if the caller gave a curve
    bool   envSettled = false;         // false: the next block starts at its level instead of moving to it
};

} // namespace mu_on
