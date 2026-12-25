#include "VoiceEngine.h"
#include <cmath>
#include <limits>

namespace
{
    constexpr double kStealFadeSecs = 0.003, kSwapFadeSecs = 0.005, kLevelGlideSecs = 0.005, kAccentGlideSecs = 0.003;
}

VoiceEngine::VoiceEngine()
{
    formatManager.registerBasicFormats();
    syncEnvelopes();
    syncFilter();
}

void VoiceEngine::prepareToPlay(double sampleRate, int blockSize)
{
    currentSampleRate = sampleRate;

    {
        const juce::SpinLock::ScopedLockType sl(bufferLock);
        playbackRatio = buffer.getNumSamples() > 0
                      ? originalSampleRate / currentSampleRate
                      : 1.0;
    }

    tempBuffer.setSize(2, blockSize, false, true, false);
    insertProc.prepare(sampleRate, blockSize);

    ampEnv.setSampleRate(sampleRate);
    filterEnv.setSampleRate(sampleRate);
    pitchEnv.setSampleRate(sampleRate);

    voiceFilter.prepare(sampleRate, blockSize, 2);

    // per-sample pitch ratio buffer + 5 ms ramp on pitchMod.
    // Pre-fill ratios with playbackRatio so SamplePlayer always receives a
    // valid positive ratio even if process() is called before the first
    // setActiveParams() — defensive against any host-init ordering quirk.
    pitchRatioBuffer.assign(static_cast<size_t>(juce::jmax(1, blockSize)), playbackRatio);
    smoothedPitchMod.reset(sampleRate, 0.005);
    smoothedPitchMod.setCurrentAndTargetValue(activeParams.pitchMod);

    levelGain .reset(sampleRate, kLevelGlideSecs);
    accentGain.reset(sampleRate, kAccentGlideSecs);
    silent = snapLevel = true;

    syncFilter();
}

VoiceEngine::DecodedSample VoiceEngine::decodeFile(const juce::File& file)
{
    DecodedSample out;
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (reader == nullptr)
        return out;

    if (reader->numChannels == 0 || reader->lengthInSamples <= 0)
        return out;
    if (reader->lengthInSamples > static_cast<juce::int64>(std::numeric_limits<int>::max()))
        return out;

    // Cap the decoded size so a huge file cannot exhaust memory (about 1 GB of floats) on the message thread.
    constexpr juce::int64 kMaxDecodedFloats = 256ll * 1024 * 1024;
    if (! (reader->sampleRate > 0.0)
        || reader->lengthInSamples * static_cast<juce::int64>(reader->numChannels) > kMaxDecodedFloats)
        return out;

    const int numSamples  = static_cast<int>(reader->lengthInSamples);
    const int numChannels = static_cast<int>(reader->numChannels);
    juce::AudioBuffer<float> temp(numChannels, numSamples);
    if (! reader->read(&temp, 0, numSamples, 0, true, true))
        return out;

    out.buffer     = std::move(temp);
    out.sampleRate = reader->sampleRate;
    return out;
}

void VoiceEngine::installSample(DecodedSample&& sample)
{
    if (! sample.isValid())
        return;

    {
        const juce::SpinLock::ScopedLockType sl(bufferLock);
        retireBufferLocked(sample.buffer);   // what is not needed any more leaves in `sample`, freed outside the lock
        originalSampleRate = sample.sampleRate;
        playbackRatio      = sample.sampleRate / currentSampleRate;
        sampleLoaded.store(true, std::memory_order_relaxed);
    }
}

// Puts `fresh` in and keeps the old audio for the fade out of it. While an earlier swap's fade still runs, that older audio
// is what sounds, so it stays and the one between is dropped. `fresh` is left holding what may be freed.
void VoiceEngine::retireBufferLocked(juce::AudioBuffer<float>& fresh) noexcept
{
    std::swap(buffer, fresh);
    if (outgoingInUse.load(std::memory_order_acquire)) return;
    std::swap(outgoing, fresh);
    outgoingRatio = playbackRatio;
    outgoingFresh.store(true, std::memory_order_relaxed);
    outgoingInUse.store(true, std::memory_order_release);
}

// Moves the sounding voices onto the replaced audio, fading, and adds those fades to the voice sum.
void VoiceEngine::fadeOutgoing(int numSamples) noexcept
{
    if (! outgoingInUse.load(std::memory_order_acquire)) return;
    if (outgoingFresh.exchange(false, std::memory_order_relaxed))
        for (auto& v : voices) v.stopWithFade((int) (kSwapFadeSecs * currentSampleRate));
    bool fading = false;
    for (auto& v : voices)
        if (v.hasTail())
        {
            v.processTail(outgoing, pitchRatioBuffer.data(), outgoingRatio / playbackRatio, tempBuffer, numSamples);
            fading = fading || v.hasTail();
        }
    if (! fading) outgoingInUse.store(false, std::memory_order_release);
}

// rt-ok-fn: hot-swap staging on the message thread; setSize(0,0) acts on a moved-from buffer and the audio thread only try-locks bufferLock
VoiceEngine::DecodedSample VoiceEngine::takeSample()
{
    DecodedSample out;
    const juce::SpinLock::ScopedLockType sl(bufferLock);
    if (! sampleLoaded.load(std::memory_order_relaxed)) return out;
    out.buffer     = std::move(buffer);
    out.sampleRate = originalSampleRate;
    buffer.setSize(0, 0);
    sampleLoaded.store(false, std::memory_order_relaxed);
    return out;
}

bool VoiceEngine::loadFile(const juce::File& file)
{
    // The file is read outside the lock; installSample holds it only to move the new buffer in.
    auto decoded = decodeFile(file);
    if (! decoded.isValid())
        return false;
    installSample(std::move(decoded));
    return true;
}

void VoiceEngine::trigger(bool isAccented, bool tied)
{
    applyPendingParams();

    // Nothing to play: process() returns before running the voices, so a trigger here would leave the
    // voices and envelopes active forever (a retired engine never drains) and fire a stale hit on a later load.
    if (! sampleLoaded.load(std::memory_order_relaxed))
        return;

    // A hit out of silence starts at its own gains; over a sounding one they glide.
    const float accent = isAccented ? juce::Decibels::decibelsToGain(activeParams.accentDb) : 1.0f;
    const bool fromSilence = silent;
    if (fromSilence) { accentGain.setCurrentAndTargetValue(accent); snapLevel = true; }
    else               accentGain.setTargetValue(accent);
    silent = false;

    // tied (pattern-legato) triggers ask SamplePlayer for a short linear
    // fade-in so the sample-voice restart against a running envelope tail
    // doesn't click. 64 samples ≈ 1.3 ms @ 48 kHz — inaudible as a fade, long
    // enough to bridge the sample[0] discontinuity. Untied triggers get 0
    // (transient-preserving for drum hits — the default behaviour).
    static constexpr int kTiedFadeInSamples = 64;
    const int fadeIn  = tied ? kTiedFadeInSamples : 0;
    // Of a voice cut by this hit. One already silent must not come back under the new hit's envelope.
    const int fadeOut = tied ? kTiedFadeInSamples : fromSilence ? 0 : (int) (kStealFadeSecs * currentSampleRate);

    // Claim a voice slot. In poly mode (default): first inactive slot wins;
    // if none, round-robin steal the oldest. In mono mode (voiceMono): every
    // hit forces slot 0 — gives classic mono-synth retrigger behaviour where
    // the previous voice is cut by the new attack.
    int claimedIndex = 0;
    if (activeParams.voiceMono)
    {
        voices[0].trigger(fadeIn, fadeOut);
    }
    else
    {
        claimedIndex = -1;
        for (int i = 0; i < MaxVoices; ++i)
        {
            if (!voices[(size_t) i].isActive()) { voices[(size_t) i].trigger(fadeIn, fadeOut); claimedIndex = i; break; }
        }
        if (claimedIndex < 0)
        {
            claimedIndex = nextVoice;
            voices[(size_t) claimedIndex].trigger(fadeIn, fadeOut);
            nextVoice = (nextVoice + 1) % MaxVoices;
        }
    }

    // tied hits skip the envelope retrigger entirely — env state carries
    // through across contiguous pattern hits, so a long decay can finally
    // breathe past the step length. The per-envelope legato flags still
    // apply on UNtied hits (i.e. when the user transitions from rest → hit, or
    // when patternLegato is disabled at the sequencer level).
    // The exception is an idle amp envelope (the engine was released, e.g. by a layer reset): there is
    // no running tail to carry, so the tied hit starts the envelopes like an untied one.
    if (tied && ampEnv.isActive())
        return;

    // Engine-level amp envelope (single ADSR for the whole engine, not per-voice).
    // An untied retrigger attacks from the level the envelope is at (mu_env::Adsr); the voice slot's sample audio
    // mixes into tempBuffer and the env multiplies the post-filter signal before
    // the insert. Tied hits on an active amp envelope already returned above so env state
    // carries across contiguous pattern hits (pattern legato unchanged).
    (void) claimedIndex;  // slot index no longer needed for env routing
    // The filter and pitch envelopes are engine-level too; they restart from zero (a cutoff or pitch step does not click).
    if (fromSilence) ampEnv.reset();   // nothing to join on to: the full attack
    filterEnv.reset();
    pitchEnv.reset();
    ampReleasing = filterReleasing = pitchReleasing = false;

    // The envelopes are idle now, so parameters that were held back during a release apply here: the new
    // note starts with the current settings (syncEnvelopes otherwise runs only when a parameter changes).
    syncEnvelopes();

    ampEnv.noteOn();
    filterEnv.noteOn();
    pitchEnv.noteOn();
}

void VoiceEngine::process(juce::AudioBuffer<float>& output, int numSamples)
{
    applyPendingParams();

    // A try-lock: the audio thread never waits for a buffer swap on the message thread (loadFile reads the
    // file outside the lock and holds it only to move the new buffer in). On contention: a silent block that
    // still keeps time, so the envelopes, the sample voices' positions and a retired engine's drain countdown
    // advance as a rendered block's do.
    const juce::SpinLock::ScopedTryLockType bufferGuard(bufferLock);
    bool contended = ! bufferGuard.isLocked();
#if defined(MU_VOICE_ENGINE_TEST_SEAM) && MU_VOICE_ENGINE_TEST_SEAM
    contended = contended || forceBufferContention.load(std::memory_order_relaxed);   // test seam, mu-core-tests only
#endif
    if (contended)
    {
        if (! sampleLoaded.load(std::memory_order_relaxed))
            return;   // a block with no sample advances nothing either
        const int skipped = juce::jmin(numSamples, tempBuffer.getNumSamples());
        for (int s = 0; s < skipped; ++s)
        {
            pitchEnv.getNextSample();
            filterEnv.getNextSample();
            ampEnv.getNextSample();
        }
        // The voices move on at the last rendered block's pitch ratios (the current ratio needs the buffer's rate,
        // which the lock holder may be changing); pitchRatioBuffer is sized to the prepared block, as tempBuffer.
        for (auto& v : voices)
            v.skip(pitchRatioBuffer.data(), juce::jmin(skipped, (int) pitchRatioBuffer.size()));
        if (retired && retireDrainBlocks > 0)
            --retireDrainBlocks;
        return;
    }

    const bool hasAudio = sampleLoaded.load(std::memory_order_relaxed) && buffer.getNumSamples() > 0 && buffer.getNumChannels() > 0;
    if (! hasAudio && ! outgoingInUse.load(std::memory_order_acquire))
        return;

    // Guard against hosts that call process() with more samples than prepareToPlay() promised.
    const int ns = juce::jmin(numSamples, tempBuffer.getNumSamples());

    // per-sample pitch ratio. Static pitch and base playback ratio fold
    // into a constant; pitch envelope (sample-accurate read) + smoothed pitchMod
    // produce the per-sample exponent.
    // the prior "defensive grow" `if (size < ns) assign(ns, ...)` was dead
    // code (audio-thread alloc that could never fire): `ns` is already clamped to
    // `tempBuffer.getNumSamples()` at the top of process() — which equals the
    // blockSize that prepareToPlay assigned to BOTH tempBuffer AND pitchRatioBuffer.
    // The two stay in lock-step because both are sized from the same blockSize
    // argument. Removing the dead assign() also removes a Tier 2 audio-thread
    // allocation hazard that would have fired if the surrounding clamp ever
    // regressed.
    // Static pitch shift clamped to ±4 octaves (octave ±3 oct = ±36 semis + semi ±12 + fine ±1
    // could otherwise reach ±49 semis; Andy's spec: accept clamping when fine adds beyond ±4 oct).
    const float baseSemitones = juce::jlimit(-48.0f, 48.0f,
                                  static_cast<float>(activeParams.pitchOctave) * 12.0f
                                + static_cast<float>(activeParams.pitchSemitones)
                                + activeParams.pitchFine / 100.0f);
    const float pitchDepth = activeParams.pitchEnvDepth;

    smoothedPitchMod.setTargetValue(activeParams.pitchMod);

    // The pitch ratio per sample. While neither the pitch envelope nor the pitch modulation moves, it is one value for the
    // whole block: computed once (the same expression, so the same bits) instead of a pow per sample.
    if (! pitchEnv.isActive() && ! smoothedPitchMod.isSmoothing())
    {
        const float semitone = baseSemitones + smoothedPitchMod.getNextValue() + pitchEnv.getNextSample() * pitchDepth;
        const double ratio   = playbackRatio * std::pow(2.0, semitone / 12.0);
        for (int s = 0; s < ns; ++s)
            pitchRatioBuffer[static_cast<size_t>(s)] = ratio;
    }
    else
    {
        for (int s = 0; s < ns; ++s)
        {
            const float envVal   = pitchEnv.getNextSample();
            const float modVal   = smoothedPitchMod.getNextValue();
            const float semitone = baseSemitones + modVal + envVal * pitchDepth;
            pitchRatioBuffer[static_cast<size_t>(s)] = playbackRatio * std::pow(2.0, semitone / 12.0);
        }
    }

    const int nCh = juce::jmin(output.getNumChannels(), tempBuffer.getNumChannels());
    tempBuffer.clear();

    // Signal chain: sample → filter → ampEnv → insert → output.
    // The ampEnv sits BETWEEN filter and insert, so:
    //   • Filter resonance / comb feedback in the filter stage is env-gated — it
    //     rings during env release and is silenced at env idle.
    //   • Insert-stage FX (Karplus, Vocoder feedback paths, reverb-style) sit
    //     AFTER the env gate, so they receive env-shaped input but their own
    //     internal state (delay-line feedback, etc.) decays at the FX's own
    //     natural rate — Karplus tails can extend past env idle.
    //   • Retired engines' insert tails are bounded: Karplus loopGain is capped
    //     at 0.9999 (decays in ~5 min worst case, sub-second typical). The
    //     `retiredDrainBlocks` counter in markRetired delays isFullyDrained by
    //     ~2 s past env-idle so audible feedback FX tails aren't cut by engine
    //     destruction during hot-swap (the env-gate at filter output keeps the
    //     retired engine's filter resonance from leaking into the next active rhythm).
    const bool swapping = outgoingInUse.load(std::memory_order_acquire);   // the tails belong to the replaced audio
    fadeOutgoing(ns);
    bool anyVoice = swapping;
    for (auto& v : voices)
    {
        if (! v.isActive() && ! v.hasTail())
            continue;
        anyVoice = true;
        v.process(buffer, pitchRatioBuffer.data(), tempBuffer, ns);
        if (! swapping)
            v.processTail(buffer, pitchRatioBuffer.data(), 1.0, tempBuffer, ns);
    }

    // Filter envelope modulates cutoff — per-block approximation. JUCE ADSR has
    // no skip() so all ns samples are advanced to keep envelope state correct,
    // but only the final sample is used to set the cutoff for the block. This is
    // intentional: the filter biquad coefficients change at most once per block
    // anyway (setCutoff is called once below), so sample-accurate cutoff modulation
    // would require a per-sample filter update loop that is not worth the cost
    // for a slowly-evolving envelope-driven filter.
    float filterEnvVal = 0.0f;
    for (int i = 0; i < ns; ++i)
        filterEnvVal = filterEnv.getNextSample();

    float modCutoff = activeParams.filterCutoff
                    * std::pow(2.0f, filterEnvVal * activeParams.filterEnvDepth / 12.0f);
    modCutoff = juce::jlimit(20.0f, 20000.0f, modCutoff);

    voiceFilter.setDrive(activeParams.filterDrive);
    voiceFilter.setLowCut(activeParams.filterLowCutHz);
    voiceFilter.setCutoff(modCutoff);
    voiceFilter.process(tempBuffer, ns, nCh);

    // Apply ampEnv to the post-filter signal BEFORE insert. Filter ringing
    // is gated; insert receives env-shaped input but feedback-based inserts
    // (Karplus, etc.) ring on past env idle from their own internal state.
    ampEnv.applyEnvelopeToBuffer(tempBuffer, 0, ns);

    // ── Insert effects (delegated to InsertProcessor) ────────────────────────
    insertProc.process(tempBuffer, ns, nCh, activeParams);
    if (insertProc.hadNonFinite())
        voiceFilter.reset();   // the bad value may have come through the filter, whose state would keep the layer silent

    if (retired && retireDrainBlocks > 0)
        --retireDrainBlocks;

    // ampLevel is dB-domain (-60..+6).
    const float level = juce::Decibels::decibelsToGain(activeParams.ampLevel, -60.0f);
    if (snapLevel) { levelGain.setCurrentAndTargetValue(level); snapLevel = false; }
    else             levelGain.setTargetValue(level);

    // A retired engine measures what it adds: a run of silent blocks after the envelope is idle ends it early.
    if (retired)
    {
        const float peak = tempBuffer.getMagnitude(0, ns) * level * accentGain.getTargetValue();
        retireSilentSamples = peak < kRetireSilentLevel ? retireSilentSamples + ns : 0;
    }
    // Judged at the end of the block: a short hit that came and went inside a long one has ended all the same.
    const int last = juce::jmin(ns, 32);
    silent = (! anyVoice || ampEnv.isSilent()) && tempBuffer.getMagnitude(ns - last, last) < kRetireSilentLevel;
    if (levelGain.isSmoothing() || accentGain.isSmoothing())
        for (int s = 0; s < ns; ++s)
        {
            const float gain = levelGain.getNextValue() * accentGain.getNextValue();
            for (int ch = 0; ch < nCh; ++ch) output.addSample(ch, s, tempBuffer.getSample(ch, s) * gain);
        }
    else
        for (int ch = 0; ch < nCh; ++ch)
            output.addFrom(ch, 0, tempBuffer, ch, 0, ns, levelGain.getTargetValue() * accentGain.getTargetValue());
}

bool VoiceEngine::hasSample() const
{
    return sampleLoaded.load(std::memory_order_relaxed);
}

void VoiceEngine::markRetired() noexcept
{
    // The caller owns the engine alone (the retire bin's tail, on the audio thread), so direct state mutation is safe.

    // Amp env noteOff is gated on ampRelToEnd:
    //  - ampRelToEnd == false: noteOff so the env enters release. ampEnv multiplies
    //    the post-filter signal during release, so filter resonance fades into the
    //    env's release curve. Insert state survives — its own feedback decay continues
    //    past env idle, drained on the `retireDrainBlocks` timer.
    //  - ampRelToEnd == true: do NOT noteOff. Env stays at sustain (or wherever decay
    //    left it); sample plays through to its natural end at that level.
    //    isFullyDrained() switches to a voices-only drain criterion in this mode.
    if (!activeParams.ampRelToEnd)
    {
        ampEnv.noteOff();
        ampReleasing = true;
    }

    // Filter / pitch envelopes — also engine-level — get a finite release. noteOff
    // so they progress to idle. Filter / insert state is NOT reset on note-off:
    // their tails ring naturally and the ampEnv release gates the output to silence
    // when env hits idle (restores FX-tail behaviour for filter resonance, comb
    // feedback, and reverb-style insert tails).
    filterEnv.noteOff();
    pitchEnv.noteOff();
    filterReleasing = pitchReleasing = true;

    // ~2 s drain budget for feedback-based inserts (a typical Karplus tail decays within it; a full-feedback one
    // rings longer and is closed by the retire bin's declick). Sampled in blocks: 2 s × sampleRate
    // / blockSize. tempBuffer.getNumSamples() == blockSize after prepareToPlay.
    const int blockSize = juce::jmax(1, tempBuffer.getNumSamples());
    retireDrainBlocks = (int) (2.0 * currentSampleRate / (double) blockSize);
    retireSilentSamples = 0;
    retireSilentHold    = juce::jmax(1, (int) (0.05 * currentSampleRate));

    retired = true;
}

void VoiceEngine::releaseHeldNote() noexcept
{
    // Same envelope release as markRetired; the engine stays live, so no retired flag or drain timer.
    if (! activeParams.ampRelToEnd)
    {
        ampEnv.noteOff();
        ampReleasing = true;
    }
    filterEnv.noteOff();
    pitchEnv.noteOff();
    filterReleasing = pitchReleasing = true;
}

bool VoiceEngine::isFullyDrained() const noexcept
{
    // SamplePlayer::isActive() == (playPos >= 0 || triggered) — a "pending trigger
    // that hasn't been picked up yet" still counts as not-drained so we never
    // destroy an engine that's about to start rendering on its next process().
    for (const auto& v : voices)
        if (v.isActive())
            return false;

    // ampRelToEnd retired engines never get noteOff'd (env stays at sustain level,
    // sample plays through unscaled). ampEnv.isActive() therefore never returns
    // false for them. Voices-finished is the sole drain criterion in that mode —
    // at which point applyEnvelopeToBuffer's gain × 0 outputs silence regardless.
    if (retired && activeParams.ampRelToEnd)
        return true;

    // Standard mode: env must be idle AND the post-env-idle drain budget exhausted.
    // Insert is now AFTER ampEnv in the chain (T12), so feedback FX (Karplus) keep
    // ringing past env idle from their own internal state. Wait the drain budget
    // so the audible tail completes before the engine is destroyed in hot-swap.
    if (ampEnv.isActive()) return false;
    if (retired && retireDrainBlocks > 0 && retireSilentSamples < retireSilentHold) return false;
    return true;
}

void VoiceEngine::clearSample()
{
    juce::AudioBuffer<float> old;   // freed after the lock
    const juce::SpinLock::ScopedLockType sl(bufferLock);
    if (! sampleLoaded.load(std::memory_order_relaxed)) return;
    retireBufferLocked(old);
    sampleLoaded.store(false, std::memory_order_relaxed);
}

void VoiceEngine::setParams(const VoiceParams& p)
{
    {
        juce::SpinLock::ScopedLockType sl(pendingLock);
        pendingParams = p;
#if defined(MU_VOICE_ENGINE_TEST_SEAM) && MU_VOICE_ENGINE_TEST_SEAM
        if (auto* hook = setParamsHoldHook.load(std::memory_order_relaxed)) hook();   // test seam, mu-core-tests only
#endif
    }
    paramsDirty.store(true, std::memory_order_release);

    // The audio a sample swap replaced, once nothing fades out of it any more.
    if (! outgoingInUse.load(std::memory_order_acquire) && outgoing.getNumSamples() > 0)
    {
        juce::AudioBuffer<float> old;
        const juce::SpinLock::ScopedLockType sl(bufferLock);
        std::swap(outgoing, old);
    }
}

void VoiceEngine::setActiveParams(const VoiceParams& p, bool isModulated)
{
    // Audio thread only — overrides activeParams with modulated values for this block.
    modulated = isModulated;
    activeParams = p;
    syncEnvelopes();
    syncFilter();
}

void VoiceEngine::applyPendingParams()
{
    if (!paramsDirty.exchange(false, std::memory_order_acquire))
        return;
    {
        // Never wait for the message thread: if setParams holds the lock, keep the old params for this
        // block and leave the flag raised so the next block picks the new ones up.
        juce::SpinLock::ScopedTryLockType sl(pendingLock);
        if (! sl.isLocked())
        {
            paramsDirty.store(true, std::memory_order_release);
            return;
        }
        params = pendingParams;
    }
    // Modulated values stay in use: the modulation pass takes the new base itself at the next block.
    if (modulated) return;
    activeParams = params;
    syncEnvelopes();
    syncFilter();
}

void VoiceEngine::syncEnvelopes()
{
    // Attack is allowed to be exactly 0 — juce::ADSR detects the zero case and
    // jumps the envelope straight to peak on noteOn (no ramp). Decay and
    // release keep a tiny floor because zero there would freeze the envelope
    // in those phases (division-by-zero on the per-sample decrement rate).
    // Sustain is amplitude, not time, so 0 is always legal there.
    constexpr float kMinDecayRelSec = 0.001f;
    const juce::ADSR::Parameters ampParams { activeParams.ampEnvAtk,
                                             juce::jmax(kMinDecayRelSec, activeParams.ampEnvDec),
                                             activeParams.ampEnvSus,
                                             juce::jmax(kMinDecayRelSec, activeParams.ampEnvRel) };
    // Only when changed and not mid-release (mu_env): ADSR::setParameters would otherwise cut a release.
    mu_env::applyParameters(ampEnv, ampParams, ampReleasing);
    mu_env::applyParameters(filterEnv, { activeParams.filterEnvAtk,
                                         juce::jmax(kMinDecayRelSec, activeParams.filterEnvDec),
                                         activeParams.filterEnvSus,
                                         juce::jmax(kMinDecayRelSec, activeParams.filterEnvRel) }, filterReleasing);
    mu_env::applyParameters(pitchEnv, { activeParams.pitchEnvAtk,
                                        juce::jmax(kMinDecayRelSec, activeParams.pitchEnvDec),
                                        activeParams.pitchEnvSus,
                                        juce::jmax(kMinDecayRelSec, activeParams.pitchEnvRel) }, pitchReleasing);
}

void VoiceEngine::syncFilter()
{
    voiceFilter.setType(activeParams.filterType);
    voiceFilter.setCutoff(activeParams.filterCutoff);
    voiceFilter.setResonance(activeParams.filterRes);
}
