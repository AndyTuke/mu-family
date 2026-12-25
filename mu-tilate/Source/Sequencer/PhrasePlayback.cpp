#include "Sequencer/PhrasePlayback.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace mu_tilate
{

void PhrasePlayback::prepare(double sampleRate, int maxBlock, bool shortWindow)
{
    player.prepare(sampleRate, maxBlock, shortWindow);
    layerFilter.prepare(sampleRate, std::max(maxBlock, kFilterPiece), 2);
    filterStep = (float) (1.0 / std::max(1.0, 0.005 * sampleRate));
    hardReset();
}

// Renders `len` frames of the player into `view`, then runs the layer's filter over them in short pieces: each piece takes the
// cutoff the layer sets, moved by the newest slice's offset and filter envelope, so the envelope sweeps the filter inside a block.
void PhrasePlayback::renderPiece(juce::AudioBuffer<float>& view, int len, const PhraseSettings& s) noexcept
{
    const int code = filterCodeOfChoice(s.filterType);
    const float target = code < 0 ? 0.0f : 1.0f;
    if (! filterSettled) { filterMix = target; filterSettled = true; }
    if (target == 0.0f && filterMix == 0.0f) { player.render(view, len); return; }
    if (code >= 0) layerFilter.setType(code);   // fading out to Off keeps the type it had
    const int nch = std::min(2, view.getNumChannels());
    for (int off = 0; off < len; off += kFilterPiece)
    {
        const int m = std::min(kFilterPiece, len - off);
        juce::AudioBuffer<float> sub(view.getArrayOfWritePointers(), view.getNumChannels(), off, m);
        player.render(sub, m);
        float octaves = 0.0f, resAdd = 0.0f;
        player.filterModulation(octaves, resAdd);
        layerFilter.setCutoff(juce::jlimit(20.0f, 20000.0f, s.cutoffHz * std::exp2(octaves)));
        layerFilter.setResonance(juce::jlimit(0.0f, 1.0f, s.resonance + resAdd));
        if (filterMix == target) { layerFilter.process(sub, m, nch); continue; }

        float dry[2][kFilterPiece];
        for (int c = 0; c < nch; ++c) std::copy_n(sub.getReadPointer(c), m, dry[c]);
        layerFilter.process(sub, m, nch);
        for (int i = 0; i < m; ++i)
        {
            filterMix = target > filterMix ? std::min(target, filterMix + filterStep) : std::max(target, filterMix - filterStep);
            for (int c = 0; c < nch; ++c) sub.setSample(c, i, dry[c][i] + (sub.getSample(c, i) - dry[c][i]) * filterMix);
        }
    }
    if (filterMix == 0.0f) layerFilter.reset();   // the next time on starts clean
}

void PhrasePlayback::reset() noexcept
{
    player.cut();   // everything, the pre-fade too; the filter runs on, since what fades still goes through it
    anchored = false;
    cutPending = false;
}

void PhrasePlayback::loopReplaced() noexcept
{
    player.cutFast();
    anchored = false;
    cutPending = false;
}

void PhrasePlayback::hardReset() noexcept
{
    layerFilter.reset();
    filterSettled = false;
    player.reset();
    anchored = false;
    cutPending = false;
}

SliceParams PhrasePlayback::paramsFor(const PhraseLoop& loop, const PhraseSettings& s, const PhraseClock& c, const TimelineBlock& b,
                                      SliceRange& range) const noexcept
{
    // The hit's own settings are offsets on top of the layer's values: level, fades, pitch, pan and both envelopes add (each sum
    // is held to its control's range). A knob set Absolute replaces the layer's value instead: its offset is the distance from the layer's
    // value, so the same sums land on the absolute value. They belong to this block, not to the slice it plays, so two hits of one slice
    // can sound different.
    const SliceSettings& own = b.own;
    auto off = [&own](OverrideField f, float layerValue) { return resolvedOffset(own, f, layerValue); };
    SliceParams p;
    p.own       = own;
    // The filter is the layer's, run over the layer's output (renderPiece); a slice voice itself does not filter.
    p.own.filterType = 0;
    p.own.pitchSemi = juce::jlimit(-24.0f, 24.0f, s.pitchSemi + off(OverrideField::PitchSemi, s.pitchSemi));
    p.own.fineCents = juce::jlimit(-100.0f, 100.0f, s.fineCents + off(OverrideField::FineCents, s.fineCents));
    p.own.pan       = juce::jlimit(-1.0f, 1.0f, s.pan + off(OverrideField::Pan, s.pan));
    p.own.ampA = juce::jmax(0.0f, s.ampA + off(OverrideField::AmpA, s.ampA));   p.own.ampD = juce::jmax(0.0f, s.ampD + off(OverrideField::AmpD, s.ampD));
    p.own.ampS = juce::jlimit(0.0f, 1.0f, s.ampS + off(OverrideField::AmpS, s.ampS));   p.own.ampR = juce::jmax(0.0f, s.ampR + off(OverrideField::AmpR, s.ampR));
    p.own.fltA = juce::jmax(0.0f, s.fltA + off(OverrideField::FltA, s.fltA));   p.own.fltD = juce::jmax(0.0f, s.fltD + off(OverrideField::FltD, s.fltD));
    p.own.fltS = juce::jlimit(0.0f, 1.0f, s.fltS + off(OverrideField::FltS, s.fltS));   p.own.fltR = juce::jmax(0.0f, s.fltR + off(OverrideField::FltR, s.fltR));
    p.own.filterEnvAmt = juce::jlimit(-1.0f, 1.0f, s.filterEnvAmt + off(OverrideField::FilterEnvAmt, s.filterEnvAmt));
    // The filter's cutoff is moved in octaves from the layer's Hz and its resonance added to the layer's: an Absolute cutoff is the
    // octaves from the layer's to the chosen Hz, an Absolute resonance the distance from the layer's.
    if (const auto& co = own.ov[(int) OverrideField::CutoffOct]; co.absolute)
        p.own.cutoffOct = juce::jlimit(-8.0f, 8.0f, std::log2(juce::jlimit(20.0f, 20000.0f, co.absValue) / std::max(1.0f, s.cutoffHz)));
    p.own.resOffset = off(OverrideField::ResOffset, s.resonance);
    // Level: an Absolute level (dB) is the hit's whole level and replaces the layer's gain.
    const float levelGain = own.ov[(int) OverrideField::LevelDb].absolute
                              ? juce::Decibels::decibelsToGain(juce::jlimit(-60.0f, 6.0f, own.ov[(int) OverrideField::LevelDb].absValue))
                              : s.gain * juce::Decibels::decibelsToGain(juce::jlimit(-12.0f, 12.0f, own.levelDb));
    p.gain      = levelGain * juce::jlimit(0.0f, 1.0f, own.volume);
    p.fadeInMs  = juce::jmax(0.0f, s.fadeInMs + off(OverrideField::FadeIn, s.fadeInMs));
    p.fadeOutMs = juce::jmax(0.0f, s.fadeOutMs + off(OverrideField::FadeOut, s.fadeOutMs));
    p.reverse   = own.reverse;
    p.holdMs    = s.holdMs;
    p.strength  = s.strength;

    // The tempo ratio is read now, at the slice start (a Stretch ratio is latched per slice). The file's own sample
    // rate is part of the re-pitch rate: nothing is resampled on load.
    const double rateFromFile = loop.fileSampleRate / c.sampleRate;
    const double matchRatio   = (s.mode == TempoMode::Match && s.loopTempo > 0.0 && c.bpm > 0.0) ? c.bpm / s.loopTempo : 1.0;   // project speed / loop speed
    const double tempoRatio   = matchRatio / (double) juce::jlimit(0.25f, 4.0f, own.retime);   // the hit's own retime (dragged edge) on top
    p.rate = (float) rateFromFile;
    if (std::abs(tempoRatio - 1.0) > 1.0e-9)
    {
        // The stretcher keeps the slice in time; the pitch share (1 - stretchMix) is its transposition, so the mix only moves the pitch.
        // Pure re-pitch (or a file not at the host rate, which the stretcher cannot take) is a plain rate change.
        const double mix = juce::jlimit(0.0, 1.0, (double) s.stretchMix);
        if (mix < 1.0e-3 || std::abs(rateFromFile - 1.0) > 1.0e-6)
            p.rate = (float) (rateFromFile * tempoRatio);
        else
        {
            p.timeRatio = (float) (1.0 / tempoRatio);
            p.own.pitchSemi += (float) (12.0 * std::log2(tempoRatio) * (1.0 - mix));
        }
    }

    range = loop.slices->slice(b.slice);
    if (loop.sliceScale != 1.0)
    {
        range.start = (int) std::lround((double) range.start * loop.sliceScale);
        range.end   = (int) std::lround((double) range.end   * loop.sliceScale);
    }
    // The hit's own trim: the start of the slice skipped, in beats of the loop's own tempo.
    if (own.trimInBeats > 0.0f && s.loopTempo > 0.0)
    {
        const int skip = (int) std::lround((double) own.trimInBeats * 60.0 / s.loopTempo * loop.fileSampleRate * loop.sliceScale);
        range.start = std::min(range.start + skip, std::max(range.start, range.end - 2));
    }
    // A block made longer than its slice runs on into the loop after it: the range grows to cover the block's length (at the hit's own
    // speed), up to the end of the audio. A block cannot be longer than the loop has audio for.
    if (b.length > 0.0 && s.loopTempo > 0.0)
    {
        const double wantedBeats = b.length / std::max(0.25, (double) own.retime);   // loop beats the block consumes
        const int wanted = (int) std::lround(wantedBeats * 60.0 / s.loopTempo * loop.fileSampleRate * loop.sliceScale);
        range.end = std::max(range.end, std::min(loop.audio->getNumSamples(), range.start + wanted));
    }
    return p;
}

void PhrasePlayback::trigger(const PhraseLoop& loop, const PhraseSettings& s, const PhraseClock& c, const TimelineBlock& b) noexcept
{
    // A hit whose slice was cropped off is silent, and still ends whatever sounds before it.
    if (b.slice < 0 || b.slice >= loop.slices->size()) { player.cutSlices(); return; }
    SliceRange range;
    const auto p = paramsFor(loop, s, c, b, range);
    player.trigger(loop.audio, range, p);
}

bool PhrasePlayback::preFor(const PhraseLoop& loop, const PhraseSettings& s, const PhraseClock& c, const TimelineBlock& b, Pre& pre) const noexcept
{
    if (b.slice < 0 || b.slice >= loop.slices->size() || ! b.own.preFade) return false;
    SliceRange whole;
    pre.params = paramsFor(loop, s, c, b, whole);
    const auto& own = pre.params.own;

    // The pre-fade is the first part of the slice played backwards, as long as asked (output time) or as the slice allows.
    const double step = std::max(0.01, (double) std::max(0.01f, pre.params.rate) * pitchRatio(own));
    const double wanted = (double) juce::jlimit(10.0f, 1000.0f, own.preLengthMs) * 0.001 * c.sampleRate * step;   // in source samples
    const int src = (int) std::min((double) whole.length(), wanted);
    if (src < 2) return false;
    // The pre-fade is the first part of what the slice will play: its start, or its end when the slice plays backwards.
    pre.range = pre.params.reverse ? SliceRange { whole.end - src, whole.end } : SliceRange { whole.start, whole.start + src };
    pre.duration = std::max(1, (int) std::lround((double) src / step));
    pre.params.gain *= juce::Decibels::decibelsToGain(juce::jlimit(-36.0f, 0.0f, own.preLevelDb));
    return true;
}

void PhrasePlayback::render(const PhraseLoop& loop, const PhraseSettings& s, const PhraseClock& c,
                            juce::AudioBuffer<float>& out, int n) noexcept
{
    // Not playing (or nothing to play): whatever is still sounding fades out, and the next start re-anchors.
    if (! c.playing || loop.audio == nullptr || loop.slices == nullptr || loop.timeline == nullptr
        || c.beatsPerSample <= 0.0 || loop.timeline->lengthBeats() <= 0.0)
    {
        if (anchored) { player.cut(); anchored = false; cutPending = false; }
        renderPiece(out, n, s);
        return;
    }

    examined = 0;
    const double L   = loop.timeline->lengthBeats();
    const double bps = c.beatsPerSample;

    // A transport jump (locate, host loop): re-anchor, the sounding slice leaves through the cut fade.
    // A tempo change inside the last call lands a little off the expected beat too: up to most of a call's length is drift,
    // and the walk below picks up where the last call left off instead of cutting the slice.
    bool fresh = ! anchored;   // a start or a jump: a block just behind the first sample (a start a hair past its beat) still fires
    double drift = anchored ? c.startBeat - expectedBeat : 0.0;
    if (std::abs(drift) > std::max({ 0.9 * (double) n * bps, 2.0 * bps, 1.0e-6 }))
    {
        drift = 0.0;
        player.cut();
        cutPending = false;
        fresh = true;
    }
    anchored = true;
    expectedBeat = c.startBeat + (double) n * bps;

    // Phase 1: walk the call in segments that do not cross the timeline's end; each segment is rendered in pieces
    // between the triggers and cuts that fall inside it.
    int done = 0;
    while (done < n)
    {
        const double absBeat = c.startBeat + (double) done * bps;
        double pos = std::fmod(absBeat, L);
        if (pos < 0.0) pos += L;
        if (pos > L - 1.0e-9) pos = 0.0;   // a hair below the end is the downbeat: its block must fire, not be skipped
        const int toWrap = std::max(1, (int) std::ceil((L - pos) / bps - 1.0e-9));
        const int segEnd = std::min(n, done + toWrap);
        const double segEndPos = pos + (double) (segEnd - done) * bps;

        // The first block that starts at or after this segment's start (a block exactly at the start fires).
        const auto& blocks = loop.timeline->blocks();
        const auto startsAt = [&blocks](double beat) { return (int) (std::lower_bound(blocks.begin(), blocks.end(), beat, [](const TimelineBlock& b, double v) { return b.start < v; }) - blocks.begin()); };
        // A segment that begins at a start, a jump or a wrap (its first frame a fraction of a sample past the beat) still fires a block on that beat.
        // A call that carries on from the last one looks back just under one sample: a block whose beat fell inside the last call's final
        // sample lands on this call's first (the last call only fires what lies a whole sample or more before its end), so it is not skipped.
        // After drift the look back starts from where that call really ended, so no block is skipped or fired twice.
        const double startTol = (fresh || done > 0) ? bps : bps * (1.0 - 1.0e-6) + drift;
        const double cutTol   = done > 0 ? 1.0e-9 : 1.0e-9 + std::max(0.0, drift);
        int bi = startsAt(pos - startTol);   // the blocks are sorted by start

        // The blocks whose pre-fade can start inside this segment: the longest pre-fade is a second, so only blocks starting
        // within that of the segment (or, for the pre-fade that wraps back to the timeline's end, within that of its start).
        const double maxLead = c.sampleRate * bps + 1.0e-9;
        const int firstCandidate = startsAt(pos);
        const bool wrapCandidates = segEndPos > L - maxLead;

        int at = done;
        int lastPreFrame = -1, lastPreBlock = -1;   // the latest pre-fade started in this segment
        while (at < segEnd)
        {
            // The next event in the segment: a block start, or the pending cut, whichever is first.
            int nextFrame = segEnd;
            enum { None, Block, Cut, PreFade } what = None;
            if (bi < (int) blocks.size() && blocks[(size_t) bi].start < segEndPos - 1.0e-9)
            {
                const int f = done + std::max(0, (int) std::ceil((blocks[(size_t) bi].start - pos) / bps - 1.0e-9));
                if (f < nextFrame) { nextFrame = f; what = Block; }
            }
            if (cutPending && cutBeat >= pos - cutTol && cutBeat < segEndPos - 1.0e-9)
            {
                const int f = done + std::max(0, (int) std::ceil((cutBeat - pos) / bps - 1.0e-9));
                if (f <= nextFrame) { nextFrame = f; what = Cut; }   // a cut at the same frame as a block goes first
            }

            // A pre-fade starts its own length before its block (wrapping to the end of the timeline for a block near the start).
            // preBlock / preFrame order the ones that fall on the same frame, and never repeat one already started in this segment.
            int preBlock = -1, preFrame = std::numeric_limits<int>::max();
            auto consider = [&](int j)
            {
                ++examined;
                Pre pre;
                if (! preFor(loop, s, c, blocks[(size_t) j], pre)) return;
                double pb = blocks[(size_t) j].start - (double) pre.duration * bps;
                if (pb < 0.0) pb += L;
                if (pb < pos - 1.0e-9 || pb >= segEndPos - 1.0e-9) return;
                const int f = done + std::max(0, (int) std::ceil((pb - pos) / bps - 1.0e-9));
                if (f < at || f > preFrame) return;
                if (f < lastPreFrame || (f == lastPreFrame && j <= lastPreBlock)) return;
                if (f < preFrame || (f == preFrame && j < preBlock)) { preFrame = f; preBlock = j; }
            };
            for (int j = firstCandidate; j < (int) blocks.size() && blocks[(size_t) j].start <= segEndPos + maxLead; ++j) consider(j);
            if (wrapCandidates)
                for (int j = 0; j < (int) blocks.size() && blocks[(size_t) j].start <= maxLead; ++j) consider(j);
            if (preBlock >= 0 && preFrame <= nextFrame) { nextFrame = preFrame; what = PreFade; }

            if (nextFrame > at)
            {
                juce::AudioBuffer<float> view(out.getArrayOfWritePointers(), out.getNumChannels(), at, nextFrame - at);
                renderPiece(view, nextFrame - at, s);
                at = nextFrame;
            }
            if (what == PreFade)
            {
                Pre pre;
                if (preFor(loop, s, c, blocks[(size_t) preBlock], pre)) player.triggerPre(loop.audio, pre.range, pre.params);
                lastPreFrame = preFrame; lastPreBlock = preBlock;
            }
            else if (what == Cut)
            {
                player.cutSlices();
                cutPending = false;
            }
            else if (what == Block)
            {
                const auto& b = blocks[(size_t) bi];
                trigger(loop, s, c, b);
                cutPending = b.length > 0.0;
                cutBeat = b.start + b.length;
                ++bi;
            }
            else
                break;
        }
        // The timeline wrapped inside this call: a pending cut that lay beyond the end is now relative to the next pass.
        if (cutPending && segEndPos >= L - 1.0e-9) cutBeat -= L;
        done = segEnd;
    }

    // Phase 2: the next hit after this call, if it is within the lead, has its stretcher primed a share at a time.
    primeNext(loop, s, c, n);
}

void PhrasePlayback::primeNext(const PhraseLoop& loop, const PhraseSettings& s, const PhraseClock& c, int n) noexcept
{
    const auto& blocks = loop.timeline->blocks();
    if (blocks.empty()) return;
    const double L   = loop.timeline->lengthBeats();
    const double bps = c.beatsPerSample;
    double pos = std::fmod(c.startBeat + (double) n * bps, L);
    if (pos < 0.0) pos += L;

    // The first block at or after the next call's start, wrapping to the timeline's first block.
    auto it = std::lower_bound(blocks.begin(), blocks.end(), pos - 1.0e-9, [](const TimelineBlock& b, double v) { return b.start < v; });
    const double ahead = it != blocks.end() ? it->start - pos : blocks.front().start + L - pos;
    const auto& b = it != blocks.end() ? *it : blocks.front();
    const double lead = kPrimeLeadBeats * (1.0 - (double) (primeStagger % 8) / 16.0);
    if (ahead > lead || b.slice < 0 || b.slice >= loop.slices->size()) return;

    SliceRange range;
    const auto p = paramsFor(loop, s, c, b, range);
    player.primeAhead(loop.audio, range, p, std::max(0, (int) std::ceil(std::max(0.0, ahead) / bps - 1.0e-9)), std::max(1, n));
}

} // namespace mu_tilate
