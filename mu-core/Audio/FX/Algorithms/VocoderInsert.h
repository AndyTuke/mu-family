#pragma once

#include "InsertAlgorithmBase.h"
#include "FxUse.h"
#include "Audio/AudioFilters.h"
#include "Audio/SoftLimit.h"
#include "Audio/FX/Algorithms/InsertSupport.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <cmath>

// 20-band Vocoder. Imprints the input signal's spectral envelope onto
// an internal carrier oscillator via band-by-band amplitude modulation.
//
// Mono mode (insertAlgo = 12): input L+R are downmixed for analysis; output
// is the same vocoded mono on both channels.
//   input → 20 analysis BPs → 20 envelope followers
//   carrier (oscillator stack) → 20 synthesis BPs (same centre freqs)
//   for each band: out += synth_band * env_band
//   sum to output, replicate L+R
//
// Stereo mode (insertAlgo = 13): separate per-channel analysis biquads and
// envelope followers, producing independent L/R vocoded output. The carrier
// and synthesis biquads are shared (same carrier signal processed per-band
// once, then scaled independently for L and R by their respective envelopes).
//   inputL → 20 analysis BPs L → 20 envelope followers L
//   inputR → 20 analysis BPs R → 20 envelope followers R
//   carrier → 20 synth BPs → outL = synthOut * envL, outR = synthOut * envR
//
// Controls (insertAlgo = 12 or 13). All values stored as whole numbers in their
// respective APVTS fields — UI knobs step in integer increments:
//   insertDrive (0..100):  Waveshape index — stored as 0..3 (0=Saw, 1=Square,
//                         2=White Noise, 3=Pink Noise). UI shows the name.
//   insertBits    (1..16):   Note index +1 — stored as 1..12 (1=C, 2=C#, … 12=B).
//                         The +1 offset means insertBits's natural minimum (1)
//                         maps to a valid note instead of a sentinel.
//   insertDither  (0..100):  Octave knob — stored as 1..5 (SPN octaves 2..6).
//   insertOutput (-24..0): Unison index — stored as -24..0 mapping linearly
//                         to voice counts (1, 3, 5, 7, 9, 11, 13) via
//                         `idx = (drvOut + 24) / 4`. This field's negative
//                         range avoided a clash with insertTone (which has
//                         a 20..20k clamp that would corrupt small-int
//                         storage).
//
// Carrier pitch (when waveshape is Saw/Square): SPN-anchored. Octave 1 = SPN C1
// = 32.7 Hz. Octave knob 1..5 spans SPN octaves 1..5 — same total span, just lower
// overall. White / Pink Noise carriers ignore Note / Octave / Unison entirely
// (no fundamental to detune).
//
// Click-free pitch + voice-count changes: every carrier oscillator uses a
// phase-continuous accumulator (`phase += inc; phase = fmod(phase, 1)`). When
// freq or unison count changes, only the increment value changes; the phase
// itself keeps its position. No discontinuity, no SmoothedValue needed.
// Bands: 20 log-spaced 4th-order band-passes (two cascaded RBJ sections, about 24 dB/oct skirts, -3 dB width matched to the
// band spacing so the bands tile the spectrum without gaps or heavy overlap); each band's envelope follower is faster in the
// highs (2 ms / 15 ms) than in the lows (8 ms / 60 ms), so bass does not ripple and consonants stay crisp. An unvoiced band
// above 8 kHz drives high-passed noise from the input's own sibilance, whatever the carrier, so "s" and "t" stay intelligible.
class VocoderInsert : public InsertAlgorithmBase
{
public:
    static constexpr mu_audio::FxUse kUse = mu_audio::FxUse::Insert;

    explicit VocoderInsert(bool stereo = false) : isStereo(stereo) {}

    void prepare(double sampleRate, int /*blockSize*/) override
    {
        currentSampleRate = sampleRate;

        // Log-spaced centre frequencies from 80 Hz → 10 kHz; the band filters and envelope times depend on the rate only, so
        // they are set here once (not on note changes).
        const float sr = (float) (sampleRate > 0.0 ? sampleRate : 44100.0);
        for (int b = 0; b < kNumBands; ++b)
        {
            const float t = (float) b / (float) (kNumBands - 1);
            bandCentres[b] = kLowBandHz
                * std::pow(kHighBandHz / kLowBandHz, t);
            const float fc = juce::jmin(bandCentres[b], 0.45f * sr);
            for (auto* f : { &analysisBp[b], &analysisBpL[b], &analysisBpR[b], &synthBp[b] }) f->set(fc, kBandQ, sr);
            const float atkMs = kEnvAttackLowMs  * std::pow(kEnvAttackHighMs  / kEnvAttackLowMs,  t);
            const float relMs = kEnvReleaseLowMs * std::pow(kEnvReleaseHighMs / kEnvReleaseLowMs, t);
            atkAlpha[b] = 1.0f - std::exp(-1.0f / (atkMs * 0.001f * sr));
            relAlpha[b] = 1.0f - std::exp(-1.0f / (relMs * 0.001f * sr));
        }
        const float hfHz = juce::jmin(kHfBandHz, 0.4f * sr);
        for (auto* f : { &hfAna[0], &hfAna[1], &hfNoise }) f->set(hfHz, sr);
        hfAtk = 1.0f - std::exp(-1.0f / (kEnvAttackHighMs  * 0.001f * sr));
        hfRel = 1.0f - std::exp(-1.0f / (kEnvReleaseHighMs * 0.001f * sr));

        reset();
    }

    void reset() override
    {
        for (int b = 0; b < kNumBands; ++b)
        {
            analysisBp[b].reset();
            synthBp   [b].reset();
            envelope  [b] = 0.0f;
            analysisBpL[b].reset();
            analysisBpR[b].reset();
            envelopeL  [b] = 0.0f;
            envelopeR  [b] = 0.0f;
        }
        for (auto& ph : phases) ph = 0.0f;
        carrierInc.fill(0.0f);
        for (auto& s  : pinkState) s = 0.0f;
        for (auto& g  : voiceGainSmooth) g = 0.0f;
        for (auto& f : hfAna) f.reset();
        hfNoise.reset();
        hfEnv[0] = hfEnv[1] = 0.0f;
        hfRng.seed(slotIndexSeed);
        rng.setSeed(seedFor(slotIndexSeed));   // a per-slot fixed seed keeps the noise carrier repeatable, so a reset slot equals a fresh one of the same index
    }

    void setSlotIndex(int slotIndex) override
    {
        slotIndexSeed = slotIndex;
        rng.setSeed(seedFor(slotIndexSeed));
        hfRng.seed(slotIndexSeed);
    }

    void process(juce::AudioBuffer<float>& buf, int ns, int nCh,
                 const VoiceParams& p, float& /*grOut*/) override
    {
        // ── Decode controls ─────────────────────────────────────────────
        // Slot 0 = Wave 0..3 (int step), Slot 1 = Unison index 0..6,
        // Slot 2 = Octave 1..5, Slot 3 = Note 1..12 (note letter = idx - 1).
        const int waveshape = juce::jlimit(0, 3,  (int) std::round(insertSlot(p, 0)));
        const int unisonIndex = juce::jlimit(0, 6,  (int) std::round(insertSlot(p, 1)));
        const int octave    = juce::jlimit(1, 5,  (int) std::round(insertSlot(p, 2)));
        const int noteIndex   = juce::jlimit(0, 11, (int) std::round(insertSlot(p, 3)) - 1);
        const int unisonN   = kUnisonVoices[unisonIndex];

        const bool noiseCarrier = (waveshape >= 2);

        // ── Carrier frequency (pitched carriers only) ──────────────────
        const float semitones  = static_cast<float>(noteIndex + 12 * (octave - 1));
        const float baseFreq   = kLowestFreq * std::pow(2.0f, semitones / 12.0f);
        const float detuneCents = kUnisonSpreadCents[unisonIndex];


        const float sr    = (float) currentSampleRate;

        // Unison voice frequency increments + per-voice gains.
        std::array<float, kMaxUnisonVoices> voiceInc { };
        std::array<float, kMaxUnisonVoices> voiceGain { };
        float gainSum = 0.0f;
        if (! noiseCarrier)
        {
            for (int v = 0; v < unisonN; ++v)
            {
                // Symmetric placement: -1..+1 across the voice count.
                const float t = (unisonN <= 1) ? 0.0f
                                : (static_cast<float>(v) - (float) (unisonN - 1) * 0.5f)
                                        / ((float) (unisonN - 1) * 0.5f);
                const float cents = t * detuneCents;
                const float fr    = baseFreq * std::pow(2.0f, cents / 1200.0f);
                voiceInc [v] = fr / sr;
                carrierInc[(size_t) v] = voiceInc[v];   // kept for the voice's fade-out if the Unison knob drops it
                // Outer voices drop to 0.4× the centre:
                //   gain = 1 - 0.6 * (|t|)
                voiceGain[v] = 1.0f - 0.6f * std::abs(t);
                gainSum     += voiceGain[v];
            }
        }
        const float gainNorm = (gainSum > 1e-6f) ? (1.0f / gainSum) : 1.0f;

        // per-sample exponential ramp toward each voice's target
        // gain. Newly-entered voices start at 0 (left over from when they were
        // beyond the unison count) and ramp up to their target over ~5 ms,
        // killing the audible "extra voices snap in at full volume" pop when
        // the user turns the Unison knob up live. Pitched carriers only — the
        // noise carrier path below ignores voiceGainSmooth (no per-voice mix).
        const float rampAlpha = 1.0f - std::exp(-1.0f / (kEntryRampMs * 0.001f * sr));

        // ── Sample loop ─────────────────────────────────────────────────
        const int nChClamped = juce::jmin(nCh, 2);
        for (int i = 0; i < ns; ++i)
        {
            // per-voice gain envelopes ramp toward each voice's target.
            for (int v = 0; v < kMaxUnisonVoices; ++v)
            {
                const float target = (v < unisonN) ? voiceGain[v] : 0.0f;
                voiceGainSmooth[v] += rampAlpha * (target - voiceGainSmooth[v]);
            }

            // ── Generate carrier ────────────────────────────────────────
            float carrier = 0.0f;
            // Saw and square with PolyBLEP corrections at each edge (Valimaki & Huovilainen 2007), so the carriers do not
            // alias. A voice the Unison knob just dropped keeps running at its last pitch while its gain fades out.
            if (waveshape == 0 || waveshape == 1)
            {
                for (int v = 0; v < kMaxUnisonVoices; ++v)
                {
                    if (v >= unisonN && voiceGainSmooth[v] < 1.0e-5f) continue;
                    const float dt = carrierInc[(size_t) v];
                    phases[v] += dt;
                    if (phases[v] >= 1.0f) phases[v] -= 1.0f;
                    const float ph = phases[v];
                    float w;
                    if (waveshape == 0)
                        w = 2.0f * ph - 1.0f - polyBlep(ph, dt);
                    else
                    {
                        const float half = ph + 0.5f >= 1.0f ? ph - 0.5f : ph + 0.5f;
                        w = (ph < 0.5f ? 1.0f : -1.0f) + polyBlep(ph, dt) - polyBlep(half, dt);
                    }
                    carrier += voiceGainSmooth[v] * w;
                }
                carrier *= gainNorm;
            }
            else if (waveshape == 2)   // White noise
            {
                carrier = rng.nextFloat() * 2.0f - 1.0f;
            }
            else                       // Pink noise (Paul Kellet)
            {
                const float w = rng.nextFloat() * 2.0f - 1.0f;
                pinkState[0] = 0.99886f * pinkState[0] + w * 0.0555179f;
                pinkState[1] = 0.99332f * pinkState[1] + w * 0.0750759f;
                pinkState[2] = 0.96900f * pinkState[2] + w * 0.1538520f;
                pinkState[3] = 0.86650f * pinkState[3] + w * 0.3104856f;
                pinkState[4] = 0.55000f * pinkState[4] + w * 0.5329522f;
                pinkState[5] = -0.7616f * pinkState[5] - w * 0.0168980f;
                carrier = pinkState[0] + pinkState[1] + pinkState[2] + pinkState[3]
                        + pinkState[4] + pinkState[5] + pinkState[6] + w * 0.5362f;
                pinkState[6] = w * 0.115926f;
                carrier *= 0.11f;   // ~unit RMS
            }

            // ── 20-band vocode ─────────────────────────────────────────
            if (isStereo)
            {
                // Stereo: separate L/R analysis, shared synthesis per band.
                const float inL = (nChClamped > 0) ? buf.getReadPointer(0)[i] : 0.0f;
                const float inR = (nChClamped > 1) ? buf.getReadPointer(1)[i] : inL;
                const float hfN = hfNoise.process(hfRng.bipolar());
                float vocoL = hfN * hfEnvelope(0, inL) * kHfBandGain, vocoR = hfN * hfEnvelope(1, inR) * kHfBandGain;
                for (int b = 0; b < kNumBands; ++b)
                {
                    const float anaL  = analysisBpL[b].process(inL);
                    const float lvlL  = std::abs(anaL);
                    const float alpL  = lvlL > envelopeL[b] ? atkAlpha[b] : relAlpha[b];
                    envelopeL[b] += alpL * (lvlL - envelopeL[b]);

                    const float anaR  = analysisBpR[b].process(inR);
                    const float lvlR  = std::abs(anaR);
                    const float alpR  = lvlR > envelopeR[b] ? atkAlpha[b] : relAlpha[b];
                    envelopeR[b] += alpR * (lvlR - envelopeR[b]);

                    const float synthOut = synthBp[b].process(carrier);
                    vocoL += synthOut * envelopeL[b];
                    vocoR += synthOut * envelopeR[b];
                }
                if (nChClamped > 0) buf.getWritePointer(0)[i] = softLimit(vocoL * kOutputGain);
                if (nChClamped > 1) buf.getWritePointer(1)[i] = softLimit(vocoR * kOutputGain);
            }
            else
            {
                // Mono: (L+R)/2 downmix for analysis, broadcast to both channels.
                float monoIn = 0.0f;
                for (int ch = 0; ch < nChClamped; ++ch)
                    monoIn += buf.getReadPointer(ch)[i];
                monoIn *= (nChClamped > 0) ? (1.0f / (float) nChClamped) : 0.0f;

                float vocoded = hfNoise.process(hfRng.bipolar()) * hfEnvelope(0, monoIn) * kHfBandGain;
                for (int b = 0; b < kNumBands; ++b)
                {
                    const float analyzed = analysisBp[b].process(monoIn);
                    const float level    = std::abs(analyzed);
                    const float alpha    = level > envelope[b] ? atkAlpha[b] : relAlpha[b];
                    envelope[b] += alpha * (level - envelope[b]);

                    const float synthOut = synthBp[b].process(carrier);
                    vocoded += synthOut * envelope[b];
                }
                for (int ch = 0; ch < nChClamped; ++ch)
                    buf.getWritePointer(ch)[i] = softLimit(vocoded * kOutputGain);
            }
        }
    }

private:
    // A 4th-order band-pass: two identical RBJ band-pass sections in series.
    struct Bp4
    {
        void set(float hz, float q, float sr) noexcept { s1.setBandPass(hz, q, sr); s2.setBandPass(hz, q, sr); }
        void reset() noexcept { s1.reset(); s2.reset(); }
        float process(float x) noexcept { return s2.process(s1.process(x)); }
        BiquadFilter s1, s2;
    };
    // A 4th-order Butterworth high-pass: two RBJ sections at Q 0.541 and 1.307.
    struct Hp4
    {
        void set(float hz, float sr) noexcept { s1.setHighPass(hz, 0.5412f, sr); s2.setHighPass(hz, 1.3066f, sr); }
        void reset() noexcept { s1.reset(); s2.reset(); }
        float process(float x) noexcept { return s2.process(s1.process(x)); }
        BiquadFilter s1, s2;
    };

    // The unvoiced band's envelope for one channel: the input above kHfBandHz, rectified and followed with the fast times.
    float hfEnvelope(int ch, float in) noexcept
    {
        const float lvl = std::abs(hfAna[ch].process(in));
        hfEnv[ch] += (lvl > hfEnv[ch] ? hfAtk : hfRel) * (lvl - hfEnv[ch]);
        return hfEnv[ch];
    }

    // The two-sample polynomial band-limited step residual for a phase t in [0, 1) advancing dt per sample.
    static float polyBlep(float t, float dt) noexcept
    {
        if (dt <= 0.0f) return 0.0f;
        if (t < dt)        { t /= dt;               return t + t - t * t - 1.0f; }
        if (t > 1.0f - dt) { t = (t - 1.0f) / dt;   return t * t + t + t + 1.0f; }
        return 0.0f;
    }

    static constexpr int   kNumBands         = 20;
    static constexpr float kLowBandHz        = 80.0f;
    static constexpr float kHighBandHz       = 10000.0f;
    // Q of each of a band's two sections: cascaded, the -3 dB width is 0.64 of one section's, about the 0.37-octave band spacing.
    static constexpr float kBandQ            = 2.6f;
    // Makeup for the band split: each band keeps only ~1/20 of the carrier and of the input envelope, so the summed
    // output is ~100x (+40 dB) below the carrier x input level. A simulation (white-noise carrier, white-noise and two-sine
    // inputs) put the ratio at 93..99, so 100/20 (the old 1/kNumBands average folded in) restores that level.
    static constexpr float kOutputGain       = 100.0f / (float) kNumBands;

    // The makeup is matched to broadband input, so a loud low-frequency onset can overshoot full scale for
    // ~16 ms (a float64 port measured up to 1.95). A soft limiter keeps the output inside +/-1: linear up to
    // kKnee, then a tanh knee that approaches 1.0 (and saturates there in float), with unity slope at the knee.
    static constexpr float kKnee             = 0.8f;
    static float softLimit(float x) noexcept { return mu_dsp::softLimit(x, kKnee); }
    // Envelope follower times, log-interpolated from the lowest band to the highest.
    static constexpr float kEnvAttackLowMs   = 8.0f,  kEnvAttackHighMs  = 2.0f;
    static constexpr float kEnvReleaseLowMs  = 60.0f, kEnvReleaseHighMs = 15.0f;
    // The unvoiced band: its edge, and its weight (it is about four bands wide, so its envelope and noise each carry ~2x a band's).
    static constexpr float kHfBandHz         = 8000.0f;
    static constexpr float kHfBandGain       = 0.25f;
    static constexpr float kLowestFreq       = 32.7f;     // SPN C1
    static constexpr int   kMaxUnisonVoices  = 13;
    // per-voice gain ramp time for Unison-up entries.
    static constexpr float kEntryRampMs      = 5.0f;

    // Voice counts per Unison knob position.
    static constexpr int   kUnisonVoices      [7] = { 1, 3, 5, 7, 9, 11, 13 };
    // Detune spread D(N) in cents per Unison position.
    static constexpr float kUnisonSpreadCents [7] = { 0.0f, 8.0f, 16.0f, 24.0f, 32.0f, 40.0f, 50.0f };

    bool isStereo = false;

    double currentSampleRate = 44100.0;

    std::array<float,        kNumBands> bandCentres { };
    // Mono analysis path.
    std::array<Bp4,          kNumBands> analysisBp;
    std::array<float,        kNumBands> atkAlpha { }, relAlpha { };   // each band's envelope attack / release coefficients
    std::array<float,        kNumBands> envelope { };
    // Stereo analysis path (isStereo only).
    std::array<Bp4,          kNumBands> analysisBpL;
    std::array<Bp4,          kNumBands> analysisBpR;
    std::array<float,        kNumBands> envelopeL { };
    std::array<float,        kNumBands> envelopeR { };
    // Shared synthesis path.
    std::array<Bp4,          kNumBands> synthBp;
    // The unvoiced band: input high-pass per channel, the noise high-pass, their envelopes and its own noise source.
    Hp4   hfAna[2], hfNoise;
    float hfEnv[2] = {}, hfAtk = 1.0f, hfRel = 1.0f;
    mu_audio::insert_support::Xorshift32 hfRng;

    // Carrier state.
    std::array<float, kMaxUnisonVoices> phases { };
    std::array<float, kMaxUnisonVoices> carrierInc { };   // each voice's last phase step (a dropped voice fades at it)
    // smoothed per-voice gain envelope. Tracks voiceGain[v] for
    // active voices and 0 for v >= unisonN. New voices climb from 0 → target
    // over ~5 ms (kEntryRampMs) so Unison-up doesn't pop.
    std::array<float, kMaxUnisonVoices> voiceGainSmooth { };
    float                                pinkState[7] = { };
    static constexpr juce::int64         kNoiseSeed = 0x6D75566F63;
    static juce::int64                   seedFor(int slot) noexcept { return kNoiseSeed ^ (juce::int64) slot; }
    int                                  slotIndexSeed = 0;
    juce::Random                         rng { kNoiseSeed };

};
