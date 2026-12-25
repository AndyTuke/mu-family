#include "SynthVoice.h"
#include "TantScales.h"

namespace mu_tant
{

void VoiceEngine::prepare(double sampleRate, int blockSize)
{
    sr = sampleRate > 0 ? sampleRate : 44100.0;
    oscs.prepare(sr);
    for (auto& g : gains) g.reset(sr, 0.005);
    dip.prepare(sr);
    haveBlock = false;
    filter1.prepare(sr, blockSize, 1);
    filter1.reset();
    filter2.prepare(sr, blockSize, 1);
    filter2.reset();
    filter1.setMinCutoffGlide(0.01);   // a small host block must not make a cutoff jump sharper
    filter2.setMinCutoffGlide(0.01);
    mono .setSize(1, blockSize, false, false, true);  mono .clear();
    mono2.setSize(1, blockSize, false, false, true);  mono2.clear();
}

void VoiceEngine::reset()
{
    oscs.reset();
    filter1.reset();
    filter2.reset();
    filter1.resetSmoothers();   // the next tenant's drive / low-cut ramp from 0, as on a fresh engine
    filter2.resetSmoothers();
    noise.reset();
    mono.clear();               // work buffers: cleared in place, never resized
    mono2.clear();
    haveBlock = false;          // the next block starts its pitch at its target (the filters snap their cutoffs after reset)
}

void VoiceEngine::setBank(const WavetableBank* b) noexcept
{
    oscs.setBank(b);
}

void VoiceEngine::setConfig(const VoiceConfig& c)
{
    cfg = c;

    // pitchOffsetSemis transposes the whole voice (0 in Free mode; the held-note
    // offset in Note mode) — added after toneToMidi so scale intervals are preserved.
    const float midi1 = toneToMidi(cfg.scaleIndex, cfg.root, cfg.osc1Octave + kBaseOctave,
                                   (float) cfg.osc1Semi + cfg.osc1ToneMod, (float) cfg.osc1Fine)
                        + cfg.pitchOffsetSemis + cfg.osc1SemiMod;
    const float midi2 = toneToMidi(cfg.scaleIndex, cfg.root, cfg.osc2Octave + kBaseOctave,
                                   (float) cfg.osc2Semi + cfg.osc2ToneMod, (float) cfg.osc2Fine)
                        + cfg.pitchOffsetSemis + cfg.osc2SemiMod;
    tgtMidi1 = midi1;
    tgtMidi2 = midi2;
    oscs.osc1.setFrequency(midiToFreq(midi1));
    oscs.osc2.setFrequency(midiToFreq(midi2));
    wanted = { cfg.osc1Wavetable, cfg.osc2Wavetable, cfg.noiseType, cfg.xmodPhaseMode, cfg.xmodAmpMode, cfg.sync, cfg.xmodFeedback };

    filter1.setType(cfg.filterType);
    filter1.setCutoff(cfg.filterCutoff);
    filter1.setResonance(cfg.filterRes);
    filter1.setDrive(cfg.filterDrive);
    filter1.setLowCut(cfg.filterLowCutHz);

    filter2.setType(cfg.filter2Type);
    filter2.setCutoff(cfg.filter2Cutoff);
    filter2.setResonance(cfg.filter2Res);
    filter2.setDrive(cfg.filter2Drive);
    filter2.setLowCut(cfg.filter2LowCutHz);

    const float db[4] = { cfg.osc1LevelDb, cfg.osc2LevelDb, cfg.noiseLevelDb, cfg.levelDb };
    for (size_t k = 0; k < gains.size(); ++k)
        gains[k].setTargetValue(juce::Decibels::decibelsToGain(db[k], -60.0f));
}

void VoiceEngine::applySwitches() noexcept
{
    live = wanted;
    oscs.osc1.setTable(live.table1);
    oscs.osc2.setTable(live.table2);
}

mu_wavetable::XModSettings VoiceEngine::xmodNow() const noexcept
{
    mu_wavetable::XModSettings xm;
    xm.phaseMode = live.phaseMode;  xm.index = cfg.xmodIndex;  xm.sync = live.sync;
    xm.feedback  = live.feedback;   xm.ampMode = live.ampMode; xm.depth = cfg.xmodDepth;
    xm.ssbHz     = cfg.xmodSsbHz;
    return xm;
}

void VoiceEngine::process(juce::AudioBuffer<float>& out, int numSamples)
{
    const int ns = juce::jmin(numSamples, mono.getNumSamples());
    if (ns <= 0) return;

    float* m = mono.getWritePointer(0);

    // Osc 1 + Osc 2 through the shared 2-lane X-Mod (Lane A phase / index, Lane B amplitude),
    // then the per-source levels + noise into the mono work buffer.
    const float tgtPos1 = cfg.osc1Pos / 255.0f, tgtPos2 = cfg.osc2Pos / 255.0f;   // a 0..255 frame index as the scan's 0..1
    if (! haveBlock)
    {
        curPos1 = tgtPos1;  curPos2 = tgtPos2;
        for (auto& g : gains) g.setCurrentAndTargetValue(g.getTargetValue());
        applySwitches();
        dip.reset();
    }
    else if (! (wanted == live)) dip.start();
    if (! haveBlock || pitchSnap) { curMidi1 = tgtMidi1;  curMidi2 = tgtMidi2; }
    haveBlock = true;
    pitchSnap = false;
    const bool pitchMoves = curMidi1 != tgtMidi1 || curMidi2 != tgtMidi2;
    oscs.beginBlock(xmodNow(), ns);
    for (int start = 0; start < ns; start += kRampChunk)
    {
        const int end = juce::jmin(ns, start + kRampChunk);
        if (pitchMoves)
        {
            // Linear in semitones across the block: the value at the end of this chunk.
            const float f = (float) end / (float) ns;
            oscs.osc1.setFrequency(midiToFreq(curMidi1 + (tgtMidi1 - curMidi1) * f));
            oscs.osc2.setFrequency(midiToFreq(curMidi2 + (tgtMidi2 - curMidi2) * f));
        }
        const float f = (float) end / (float) ns;
        oscs.osc1.setPosition(curPos1 + (tgtPos1 - curPos1) * f);
        oscs.osc2.setPosition(curPos2 + (tgtPos2 - curPos2) * f);
        for (int i = start; i < end; ++i)
        {
            float dipGain = 1.0f;
            if (dip.isActive())
            {
                bool atBottom = false;
                dipGain = dip.next(atBottom);
                if (atBottom) { applySwitches(); oscs.beginBlock(xmodNow(), ns); }
            }
            const auto o = oscs.next();
            const float n = noise.render(static_cast<NoiseGen::Type>(live.noiseType));
            const float mix = o.carrier * gains[0].getNextValue() + o.modulator * gains[1].getNextValue() + n * gains[2].getNextValue();
            m[i] = mix * gains[3].getNextValue() * dipGain;
        }
    }
    oscs.endBlock();
    curPos1 = tgtPos1;  curPos2 = tgtPos2;
    curMidi1 = tgtMidi1;  curMidi2 = tgtMidi2;

    // Dual filter, series or parallel. A cutoff that moved since the last block (the filter envelope, modulation) glides
    // there across the block inside MultiModeFilter, so it does not step once per block.
    if (cfg.filterSeries)
    {
        // Series: signal passes through filter1 then filter2.
        filter1.process(mono, ns, 1);
        filter2.process(mono, ns, 1);
    }
    else
    {
        // Parallel: both filters see the same input; outputs are averaged.
        mono2.copyFrom(0, 0, mono, 0, 0, ns);
        filter1.process(mono,  ns, 1);
        filter2.process(mono2, ns, 1);
        // Mix: 0.5× each so combined level matches a single filter.
        auto* a = mono .getWritePointer(0);
        const auto* b = mono2.getReadPointer(0);
        for (int i = 0; i < ns; ++i) a[i] = (a[i] + b[i]) * 0.5f;
    }

    // Sum the mono voice into every output channel.
    for (int ch = 0; ch < out.getNumChannels(); ++ch)
        out.addFrom(ch, 0, mono, 0, 0, ns);
}

} // namespace mu_tant
