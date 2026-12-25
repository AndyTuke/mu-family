#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include "Audio/Wavetable/XModOscPair.h"   // mu-core: wavetable oscs + 2-lane X-Mod (shared with mu-Toni)
#include "Audio/MultiModeFilter.h"          // mu-core (reused unchanged)
#include "Audio/SwitchDip.h"
#include "Audio/NoiseSeed.h"               // mu-core: per-slot, per-instance noise seeding

// mu-tant per-layer voice (design-voice.md "Per-slot voice chain").
//   Osc1 + Osc2 --(FM / Sync)--> mix --> Filter --> out (to caller)
// Free-running drone: no note-on/off, no amp/pitch/filter envelopes.
// Gate, filter envelope, pitch envelope, and the mu-core insert are applied
// by the caller (PluginProcessor::renderVoice) after process() returns.
namespace mu_tant
{

using mu_wavetable::WavetableBank;
using mu_wavetable::Wavetable;
using mu_wavetable::WavetableOscillator;

struct VoiceConfig
{
    int   root        = 0;     // 0..11 (C..B) — tonal centre, shared by both oscs
    int   scaleIndex    = 0;     // index into kScales

    // Per-oscillator pitch — all integer-stepped.
    //   octave : -3..+3 offset from the base octave
    //   semi   : -12..+12 scale-degree offset (scale-quantised — see TantScales.h)
    //   fine   : -100..+100 cents off-grid detune
    int   osc1Octave  = 0,   osc2Octave = 0;
    int   osc1Semi    = 0,   osc2Semi   = 2;
    int   osc1Fine    = 0,   osc2Fine   = 0;

    // Fractional semitone offset from the pitch envelope + smooth pitch modulation.
    // Kept separate from the integer osc{1,2}Semi base so smooth sources glide rather
    // than stepping; stepped modulators instead snap osc{1,2}Semi (melodies).
    float osc1SemiMod = 0.0f, osc2SemiMod = 0.0f;   // chromatic semitone offset added after the scale (pitch envelope)
    float osc1ToneMod = 0.0f, osc2ToneMod = 0.0f;   // fractional scale-degree offset added to Semi (smooth Semi modulation)

    // Pitch-envelope depth (±24 semitones) per osc — consumed by applyPitchEnvelope.
    // Held in the config so modulation of the depth (a mod destination) is honoured.
    float osc1PitchEnvDepth = 0.0f, osc2PitchEnvDepth = 0.0f;

    // Wavetable scan position — frame index 0..255 (256-frame Serum/Vital tables).
    float osc1Pos     = 0.0f, osc2Pos    = 0.0f;

    // Selected wavetable (index into the shared WavetableBank).
    int   osc1Wavetable = 0,  osc2Wavetable = 0;

    // Cross-modulation — 2-lane bus model (mu-tant-xmod-design.md).
    // Lane A — phase / index bus (one index, mutually-exclusive mode, two toggles).
    int   xmodPhaseMode = 1;     // 0=FM (true freq-mod), 1=PM (default, drone-safe), 2=TZFM
    float xmodIndex     = 0.0f;  // 0..1 modulation index (osc2 → osc1)
    bool  sync          = false; // hard sync: osc1 wrap resets osc2 phase
    bool  xmodFeedback  = false; // mutual feedback FM: osc1's prev output phase-mods osc2
    // Lane B — amplitude / multiply bus (one bipolar depth, 3-way mode switch).
    int   xmodAmpMode   = 0;     // 0=AM (carrier kept), 1=RM (carrier suppressed), 2=SSB (freq shift)
    float xmodDepth     = 0.0f;  // -1..1: centre=off; AM/RM amount; sign flips modulator phase
    float xmodSsbHz     = 0.0f;  // SSB shift (Hz, bipolar; sign = shift up/down)

    // Per-source levels (replace the old single osc-balance "mix"). dB.
    float osc1LevelDb = 0.0f, osc2LevelDb = -6.0f;
    float noiseLevelDb = -60.0f;   // -60 dB ≡ off
    int   noiseType    = 0;        // 0=White, 1=Pink

    // Filter 1
    int   filterType      = 0;
    float filterCutoff    = 8000.0f;
    float filterRes       = 0.2f;
    float filterEnvDepth  = 1.0f;
    float filterDrive     = 0.0f;
    float filterLowCutHz  = 0.0f;

    // Filter 2
    int   filter2Type     = 0;
    float filter2Cutoff   = 8000.0f;
    float filter2Res      = 0.2f;
    float filter2EnvDepth = 1.0f;
    float filter2Drive    = 0.0f;
    float filter2LowCutHz = 0.0f;

    bool  filterSeries    = true;   // true = series (F1→F2), false = parallel (mix)

    float levelDb         = -6.0f; // slot output level (feeds the mixer channel)

    // Note-mode pitch-track transpose (semitones, 0 in Free mode). Added to both
    // oscillators' final MIDI pitch so a held MIDI note shifts the whole drone's
    // tonal centre while scale intervals + per-osc oct/semi/fine still apply.
    float pitchOffsetSemis = 0.0f;
};

// White + Pink noise generator. Pink uses Paul Kellet's economy filter
// (3-pole approximation) — cheap, no allocation, stable.
class NoiseGen
{
public:
    NoiseGen() : rng(seedFor(0, 0)) {}
    explicit NoiseGen(juce::int64 seed) : rng(seed) {}   // fixed stream, for tests
    enum Type { White = 0, Pink = 1 };

    float render(Type type) noexcept
    {
        const float white = rng.nextFloat() * 2.0f - 1.0f;
        if (type == White) return white;

        // Paul Kellet's economy pink filter.
        b0 = 0.99765f * b0 + white * 0.0990460f;
        b1 = 0.96300f * b1 + white * 0.2965164f;
        b2 = 0.57000f * b2 + white * 1.0526913f;
        const float pink = b0 + b1 + b2 + white * 0.1848f;
        return pink * 0.2f;   // scale to roughly ±1
    }

    // Clears the pink filter's memory (the random stream runs on).
    void reset() noexcept { b0 = b1 = b2 = 0.0f; }

    // Restarts the stream from the seed for this slot under the instance salt: layers do not share one sequence,
    // and salt 0 (deterministic mode) makes a slot's noise bit-repeatable.
    void setSlotIndex(int slot, juce::int64 salt = 0) noexcept { rng.setSeed(seedFor(slot, salt)); }

private:
    static constexpr juce::int64 kSeed = 0x6D754E6F;   // "muNo"
    static juce::int64 seedFor(int slot, juce::int64 salt) noexcept { return mu_core::noiseSeedFor(kSeed, salt, slot); }
    juce::Random rng;
    float b0 = 0.0f, b1 = 0.0f, b2 = 0.0f;
};

class VoiceEngine
{
public:

    void prepare(double sampleRate, int blockSize);
    void setBank(const WavetableBank* b) noexcept;
    void setSlotIndex(int slot, juce::int64 salt = 0) noexcept { noise.setSlotIndex(slot, salt); }   // per-slot, per-instance noise seed
    void reset();   // clears filter, smoother, noise and cross-modulation memory without allocating (oscillator phase runs on)
    void setConfig(const VoiceConfig& c);   // recomputes osc frequencies + filter
    // The next block starts at its own pitch: a note that begins from silence does not slide in from the last one.
    void snapPitch() noexcept { pitchSnap = true; }

    // Renders the voice and ADDS it into `out` (stereo). numSamples <= prepared block size.
    void process(juce::AudioBuffer<float>& out, int numSamples);

private:
    mu_wavetable::XModOscPair oscs;   // Osc 1 (carrier) + Osc 2 (modulator) with the 2-lane X-Mod
    NoiseGen                 noise;
    MultiModeFilter          filter1, filter2;
    VoiceConfig              cfg;
    juce::AudioBuffer<float> mono;    // primary 1-channel work buffer
    juce::AudioBuffer<float> mono2;   // second buffer for parallel filter path
    double                   sr   = 44100.0;

    // The levels, glided over 5 ms: osc 1, osc 2, noise, slot.
    std::array<juce::SmoothedValue<float>, 4> gains;

    // The settings that jump the wave when they change (tables, cross-mod modes, noise colour): taken at the bottom of a dip.
    struct Switches
    {
        int  table1 = 0, table2 = 0, noiseType = 0, phaseMode = 1, ampMode = 0;
        bool sync = false, feedback = false;
        bool operator==(const Switches& o) const noexcept
        {
            return table1 == o.table1 && table2 == o.table2 && noiseType == o.noiseType && phaseMode == o.phaseMode
                && ampMode == o.ampMode && sync == o.sync && feedback == o.feedback;
        }
    } wanted, live;
    mu_core::SwitchDip dip;
    void applySwitches() noexcept;
    mu_wavetable::XModSettings xmodNow() const noexcept;

    // The block-rate pitch (pitch envelope and modulation) ramps from the last block's value to this block's across the
    // block, so a fast envelope does not step once per block and the sound does not depend on the host buffer size (the
    // filter cutoffs glide the same way inside MultiModeFilter). cur* is where the last block ended, tgt* what setConfig
    // asked for; haveBlock is false until a block has run (and after reset), so the first block starts at its target.
    static constexpr int kRampChunk = 32;   // samples between control updates inside a block
    float curMidi1 = 0.0f, curMidi2 = 0.0f, tgtMidi1 = 0.0f, tgtMidi2 = 0.0f;
    float curPos1 = 0.0f, curPos2 = 0.0f;   // the wavetable positions, 0..1, ramped the same way
    bool  haveBlock = false, pitchSnap = false;
};

} // namespace mu_tant
