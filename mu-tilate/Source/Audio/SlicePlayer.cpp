#include "Audio/SlicePlayer.h"

#include "signalsmith-stretch.h"   // ThirdParty/signalsmith-stretch (MIT)

#include <algorithm>
#include <cmath>
#include <array>
#include <limits>

namespace mu_tilate
{

namespace
{
    // The hit's envelope: a linear fade in over the first `envIn` of its length and a fade out over the last `envOut` (the corners
    // dragged on the timeline). 1 when the hit has none.
    float hitEnvelope(int hitLen, const SliceSettings& own, float expIn, float expOut, int age) noexcept
    {
        if (hitLen <= 0 || (own.envIn <= 0.0f && own.envOut <= 0.0f)) return 1.0f;
        float env = 1.0f;
        const float inLen = own.envIn * (float) hitLen, outLen = own.envOut * (float) hitLen;
        // Each fade is a power curve (envCurveExponent), straight when its bend is 0.
        if (inLen > 1.0f && (float) age < inLen)
        {
            const float x = std::min(1.0f, (float) (age + 1) / inLen);
            env = expIn == 1.0f ? x : std::pow(x, expIn);
        }
        const float left = (float) (hitLen - age - 1);   // 0 on the hit's last sample, so a fade-out ends at silence
        if (outLen > 1.0f && left < outLen)
        {
            const float x = std::max(0.0f, left / outLen);
            env *= expOut == 1.0f ? x : std::pow(x, expOut);
        }
        return env;
    }
}

using Stretch = signalsmith::stretch::SignalsmithStretch<float>;

namespace
{
    // The anti-aliasing kernel for reads above the source rate: a Blackman-windowed sinc, kSincZeros zero crossings each side,
    // tabulated at kSincRes points per crossing (read with linear interpolation). Built once, before any audio runs.
    constexpr int kSincZeros = 4, kSincRes = 512, kSincSize = kSincZeros * kSincRes + 2;
    constexpr double kMaxSincSpeed = 8.0;   // faster reads are filtered as if at 8x (bounds the taps per sample)

    const std::array<float, kSincSize>& sincTable() noexcept
    {
        static const std::array<float, kSincSize> table = []
        {
            std::array<float, kSincSize> t {};
            for (int k = 0; k < kSincSize; ++k)
            {
                const double u = (double) k / (double) kSincRes;   // 0 .. kSincZeros (+ a guard point)
                const double sinc = u < 1.0e-9 ? 1.0 : std::sin(juce::MathConstants<double>::pi * u) / (juce::MathConstants<double>::pi * u);
                const double w = u >= (double) kSincZeros ? 0.0
                               : 0.42 + 0.5 * std::cos(juce::MathConstants<double>::pi * u / kSincZeros)
                                      + 0.08 * std::cos(2.0 * juce::MathConstants<double>::pi * u / kSincZeros);
                t[(size_t) k] = (float) (sinc * w);
            }
            return t;
        }();
        return table;
    }
}


// The two stretchers (the sounding slice and one being cut off), built once in prepare. Seeded constructors only:
// the default one calls std::random_device. Never setFreqMap or a pitch map here: that path can allocate.
struct SlicePlayer::StretchState
{
    std::array<Stretch, kStretchers> st { Stretch(1L), Stretch(2L), Stretch(3L) };
    std::array<std::vector<float>, 2> in;    // per channel: seek pre-roll or one block's input
    std::array<std::vector<float>, 2> out;   // per channel: one block's stretched output

    // Each stretcher's prime (beginPrime / advancePrime): what it is for (the key a trigger matches), the seek's input start
    // and length, the surplus input that renders the pre-roll, the pre-roll's length (outputLatency) and how far it has got.
    struct Prime
    {
        const juce::AudioBuffer<float>* src = nullptr;
        SliceRange range;
        double ratio = 1.0, pitch = 1.0;
        int    startAge = 0;
        int    from = 0, seekLen = 0, surplus = 0, len = 0, outDone = 0, inDone = 0;
        bool   pending = false;   // made ahead for a hit not yet triggered (no voice owns it)
        bool   ready   = false;   // complete: the pre-roll has become the overlay
    };
    std::array<Prime, kStretchers> prime {};
    // [stretcher][channel]: the pre-roll output, then (once complete) its reversed negation, the overlay that
    // outputSeek would add into the stretcher's next output (it is added to renderStretched's output instead).
    std::array<std::array<std::vector<float>, 2>, kStretchers> preRoll;
};

SlicePlayer::SlicePlayer() = default;
SlicePlayer::~SlicePlayer() = default;

void SlicePlayer::prepare(double sampleRate, int maxBlockSize, bool shortWindow)
{
    sr = sampleRate > 0.0 ? sampleRate : 48000.0;
    maxBlock = std::max(16, maxBlockSize);
    sincTable();   // built here, on the message thread, never first on the audio thread
    const double cutSamples = std::max(1.0, (double) kCutFadeMs * 0.001 * sr);
    cutStep = (float) (1.0 / cutSamples);

    // Every stretcher is stereo and configured once; the analysis window is the per-layer choice.
    stretch = std::make_unique<StretchState>();
    for (auto& s : stretch->st)
    {
        // Split computation at every rate: one hop's FFTs would otherwise run inside a single callback, and layers started on
        // the same step would line their hops up in the same block. The library spreads the hop's work over the hop
        // instead, at the price of one interval more latency (hidden in the prime). Above 96 kHz the short window is used
        // whatever the layer asks: the default one's prime costs about four times as much and does not fit the blocks.
        const bool split = true;
        if (shortWindow || sr > 96000.0) s.configure(2, (int) (0.03 * sr), (int) (0.0075 * sr), split);
        else                             s.presetDefault(2, (float) sr, split);
    }
    for (auto& pr : stretch->preRoll)
        for (auto& ch : pr) ch.assign((size_t) std::max(1, stretch->st[0].outputLatency()), 0.0f);

    // Scratch: the largest seek (at the largest ratio) and the largest block's input at the smallest ratio.
    const auto& s0 = stretch->st[0];
    const int seekMax  = s0.inputLatency() + (int) std::ceil((double) s0.outputLatency() / (double) kMinTimeRatio) + 16;
    const int blockMax = (int) std::ceil((double) maxBlock / (double) kMinTimeRatio) + 16;
    for (int c = 0; c < 2; ++c)
    {
        stretch->in[(size_t) c].assign((size_t) std::max(seekMax, blockMax), 0.0f);
        stretch->out[(size_t) c].assign((size_t) maxBlock, 0.0f);
    }
    reset();
}

void SlicePlayer::reset() noexcept
{
    for (auto& v : voices) v = Voice {};
    for (auto& v : preVoices) v = Voice {};
    dropPendingPrimes();
}

void SlicePlayer::dropPendingPrimes() noexcept
{
    if (stretch != nullptr)
        for (auto& pr : stretch->prime) pr.pending = false;
    lastAhead = {};
}

bool SlicePlayer::isActive() const noexcept
{
    for (const auto& v : voices)
        if (v.active) return true;
    for (const auto& pv : preVoices)
        if (pv.active) return true;
    return false;
}

void SlicePlayer::cut() noexcept
{
    cutSlices();
    dropPendingPrimes();
    for (auto& pv : preVoices)
        if (pv.active && ! pv.fading) { pv.fading = true; pv.cutStep = cutStep; }
}

void SlicePlayer::cutFast() noexcept
{
    cut();
    const float step = (float) (1.0 / (0.005 * sr));
    for (auto& v : voices)     v.cutStep = std::max(v.cutStep, step);
    for (auto& pv : preVoices) pv.cutStep = std::max(pv.cutStep, step);
}

void SlicePlayer::triggerPre(const juce::AudioBuffer<float>* src, SliceRange range, const SliceParams& p) noexcept
{
    if (src == nullptr) return;
    range.start = juce::jlimit(0, src->getNumSamples(), range.start);
    range.end   = juce::jlimit(range.start, src->getNumSamples(), range.end);
    if (range.length() <= 0 || src->getNumChannels() <= 0) return;

    const double pitch = pitchRatio(p.own);
    Voice v;
    v.own = SliceParams().own;   // a flat gate: the swell shapes itself, the slice's envelopes are not its own
    v.src = src;
    v.range = range;
    // Played backwards ending at the slice's first sample; for a slice that itself plays backwards, forwards ending at its last.
    v.step = (p.reverse ? 1.0 : -1.0) * (double) std::max(0.01f, p.rate) * pitch;
    v.pos = p.reverse ? (double) range.start : (double) (range.end - 1);
    v.gain = p.gain;
    v.cutStep = cutStep;
    v.swell = true;
    v.fadeInLen = std::max(1, (int) std::lround((double) range.length() / std::fabs(v.step)));   // the swell lasts the whole voice
    v.fadeOutLen = 1;
    v.active = true;

    // Tone: negative darkens (low-pass down to 250 Hz), positive thins (high-pass up to 2 kHz).
    const float tone = juce::jlimit(-1.0f, 1.0f, p.own.preTone);
    if (tone < -0.01f)     { v.own.filterType = 1; v.own.cutoffHz = 20000.0f * std::pow(0.0125f, -tone); }
    else if (tone > 0.01f) { v.own.filterType = 2; v.own.cutoffHz = 20.0f * std::pow(100.0f, tone); }
    mu_core::equalPowerPan(p.own.pan, v.panL, v.panR);   // equal power; a mono output ignores it
    // A free pre-fade voice, else the one furthest into its cut. Taking the last free one starts the oldest swell's cut, so
    // there is a silent voice again by the time the next is wanted.
    Voice* slot = nullptr;
    Voice* oldest = nullptr;
    int free = 0;
    for (auto& pv : preVoices)
    {
        if (! pv.active) { ++free; if (slot == nullptr) slot = &pv; }
        else if (! pv.fading && (oldest == nullptr || pv.age > oldest->age)) oldest = &pv;
    }
    if (slot == nullptr)
    {
        slot = &preVoices[0];
        for (auto& pv : preVoices) if (pv.cutGain < slot->cutGain) slot = &pv;
    }
    else if (free == 1 && oldest != nullptr) oldest->fading = true;
    *slot = v;
}

void SlicePlayer::cutSlices() noexcept
{
    for (auto& v : voices)
        if (v.active && ! v.fading)
        {
            // The release: the amp fades out over the longer of the cut fade and the slice's amp release.
            v.fading = true;
            v.cutStep = std::min(cutStep, (float) (1.0 / std::max(1.0, (double) v.own.ampR * 0.001 * sr)));
            v.fltRelStep = std::min(cutStep, (float) (1.0 / std::max(1.0, (double) v.own.fltR * 0.001 * sr)));
        }
}

bool SlicePlayer::filterModulation(float& octaves, float& resAdd) const noexcept
{
    octaves = 0.0f; resAdd = 0.0f;
    const Voice* newest = nullptr;
    for (const auto& v : voices)
        if (v.active && ! v.swell && (newest == nullptr || v.age < newest->age)) newest = &v;
    if (newest == nullptr) return false;
    const auto& o = newest->own;
    // The envelope moves the cutoff up to five octaves, and fades out over its release once the slice is cut.
    const float env = mu_core::adsAtAge((double) newest->age, o.fltA, o.fltD, o.fltS, sr) * (1.0f - newest->fltRel);
    octaves = o.cutoffOct + o.filterEnvAmt * env * 5.0f;
    resAdd  = o.resOffset;
    return true;
}

bool SlicePlayer::insertOffsets(float (&out)[4], unsigned& absMask) const noexcept
{
    absMask = 0;
    for (auto& o : out) o = 0.0f;
    const Voice* newest = nullptr;
    for (const auto& v : voices)
        if (v.active && ! v.swell && (newest == nullptr || v.age < newest->age)) newest = &v;
    if (newest == nullptr) return false;
    for (int i = 0; i < 4; ++i)
    {
        const auto& ov = newest->own.ov[(int) OverrideField::Ins0 + i];
        out[i] = ov.absolute ? ov.absValue : newest->own.insOff[i];
        if (ov.absolute) absMask |= 1u << i;
    }
    return true;
}

int SlicePlayer::newestAge() const noexcept
{
    int age = std::numeric_limits<int>::max();
    for (const auto& v : voices)
        if (v.active && ! v.swell) age = std::min(age, v.age);
    return age;
}

bool SlicePlayer::sendOffsets(float (&out)[3], unsigned& absMask) const noexcept
{
    absMask = 0;
    for (auto& o : out) o = 0.0f;
    const Voice* newest = nullptr;
    for (const auto& v : voices)
        if (v.active && ! v.swell && (newest == nullptr || v.age < newest->age)) newest = &v;
    if (newest == nullptr) return false;
    for (int i = 0; i < 3; ++i)
    {
        const auto& ov = newest->own.ov[(int) OverrideField::Send0 + i];
        out[i] = ov.absolute ? ov.absValue : newest->own.sendOff[i];
        if (ov.absolute) absMask |= 1u << i;
    }
    return true;
}

void SlicePlayer::updateFilter(Voice& v) noexcept
{
    const auto& o = v.own;
    // The cutoff moves up to five octaves with the filter envelope, which fades to 0 over its release once the slice is cut.
    const float env = mu_core::adsAtAge((double) v.age, o.fltA, o.fltD, o.fltS, sr) * (1.0f - v.fltRel);
    v.svf.setTap(o.filterType == 1 ? mu_core::TptSvf::Tap::lowpass : (o.filterType == 2 ? mu_core::TptSvf::Tap::highpass : mu_core::TptSvf::Tap::bandpass));
    v.svf.setCoefficients(o.cutoffHz * (float) std::exp2((double) o.filterEnvAmt * (double) env * 5.0), o.resonance, sr);
}

// One frame through the slice's shaping. State-variable filter: Cytomic's linear trapezoidal (zero-delay) form.
void SlicePlayer::emit(Voice& v, juce::AudioBuffer<float>& out, int index, float* frame, int channels, float gain) noexcept
{
    if (v.own.filterType > 0)
    {
        if (v.age % kFilterUpdate == 0) updateFilter(v);
        for (int ch = 0; ch < channels; ++ch) frame[ch] = v.svf.process(frame[ch], ch);
    }
    const float g = gain * mu_core::adsAtAge((double) v.age, v.own.ampA, v.own.ampD, v.own.ampS, sr);
    for (int ch = 0; ch < channels; ++ch)
        out.getWritePointer(ch)[index] += g * frame[ch] * (channels == 2 ? (ch == 0 ? v.panL : v.panR) : 1.0f);
    if (v.fading) v.fltRel = std::min(1.0f, v.fltRel + v.fltRelStep);
}

void SlicePlayer::trigger(const juce::AudioBuffer<float>* src, SliceRange range, const SliceParams& p) noexcept
{
    // The slice is clamped to the loop; an empty or missing slice is a gap, which still cuts what was sounding.
    cutSlices();
    if (src == nullptr) return;
    range.start = juce::jlimit(0, src->getNumSamples(), range.start);
    range.end   = juce::jlimit(range.start, src->getNumSamples(), range.end);
    if (range.length() <= 0 || src->getNumChannels() <= 0) return;

    // Take a free voice; with none free, steal the one that has been fading longest (lowest cut gain).
    Voice* slot = nullptr;
    for (auto& v : voices)
        if (! v.active) { slot = &v; break; }
    if (slot == nullptr)
    {
        slot = &voices[0];
        for (auto& v : voices)
            if (v.cutGain < slot->cutGain) slot = &v;
    }

    // Taking a voice that still sounds is a click, so this hit must not leave the next one without a free voice: when it
    // takes the last, the furthest faded of the others ends through the short cut fade, whatever its release.
    Voice* oldest = nullptr;
    int busy = 0;
    for (auto& v : voices)
        if (v.active && &v != slot)
        {
            ++busy;
            if (oldest == nullptr || v.cutGain < oldest->cutGain) oldest = &v;
        }
    if (busy == kVoices - 1) oldest->cutStep = cutStep;

    // The pitch settings as a rate: semitones and cents. A stretched slice takes them as the stretcher's transposition.
    const double pitch = pitchRatio(p.own);
    const float rate = std::max(0.01f, p.rate);
    Voice v;
    v.own = p.own;
    v.pitch = pitch;
    v.cutStep = cutStep;
    mu_core::equalPowerPan(p.own.pan, v.panL, v.panR);   // equal power; a mono output ignores it
    v.src        = src;
    v.range      = range;
    v.step       = (p.reverse ? -(double) rate : (double) rate) * pitch;
    v.pos        = p.reverse ? (double) (range.end - 1) : (double) range.start;
    v.gain       = p.gain;
    v.fadeInLen  = std::max(1, (int) std::lround((double) p.fadeInMs  * 0.001 * sr));
    v.fadeOutLen = std::max(1, (int) std::lround((double) p.fadeOutMs * 0.001 * sr));
    v.hitLen     = std::max(1, (int) std::lround((double) range.length() / std::fabs(v.step)));
    v.envInExp   = envCurveExponent(p.own.envInCurve);
    v.envOutExp  = envCurveExponent(p.own.envOutCurve);
    if (v.own.filterType > 0) updateFilter(v);   // the filter is set from the first sample, not from the first update step
    v.active     = true;

    // A stretched slice: rate 1, forwards, a ratio that is not 1, and a stretcher free to take (one is always free unless
    // every one is held by a fading voice; then the slice plays unstretched rather than steal one mid-fade).
    const auto hit = stretchHitFor(src, range, p);
    if (hit.stretched)
    {
        bool used[kStretchers] = {};
        for (const auto& o : voices)
            if (o.active && &o != slot && o.stretcher >= 0) used[o.stretcher] = true;
        // A prime made ahead for exactly this hit is taken over; else a free stretcher with no prime pending, else any free one.
        int idx = -1;
        bool primedAhead = false;
        for (int i = 0; i < kStretchers && idx < 0; ++i)
            if (! used[i] && primeMatches(i, src, range, hit.ratio, hit.pitch, hit.holdSamples)) { idx = i; primedAhead = true; }
        for (int i = 0; i < kStretchers && idx < 0; ++i)
            if (! used[i] && ! stretch->prime[(size_t) i].pending) idx = i;
        for (int i = 0; i < kStretchers && idx < 0; ++i)
            if (! used[i]) idx = i;
        if (idx >= 0)
        {
            v.stretcher   = idx;
            v.ratio       = hit.ratio;
            v.total       = std::max(1, (int) std::lround((double) range.length() * v.ratio));
            v.hitLen      = v.total;
            v.holdSamples = hit.holdSamples;
            v.xfSamples   = v.holdSamples > 0 ? std::max(1, (int) std::lround((double) kStretchFadeMs * 0.001 * sr)) : 0;
            v.startAge    = hit.holdSamples;
            *slot = v;
            // The prime targets the end of the hold. No dry head: the stretch must sound from the first sample, so what is
            // left of it is done here (all of it when nothing was primed ahead); with a head it is spread over the hold.
            if (! primedAhead) beginPrime(idx, src, range, hit.ratio, hit.pitch, hit.holdSamples);
            stretch->prime[(size_t) idx].pending = false;   // the voice owns it now
            if (slot->holdSamples == 0) advancePrime(idx, std::numeric_limits<int>::max());
            adoptPrime(*slot);
            return;
        }
    }
    *slot = v;
}

SlicePlayer::StretchHit SlicePlayer::stretchHitFor(const juce::AudioBuffer<float>* src, SliceRange range, const SliceParams& p) const noexcept
{
    StretchHit h;
    const float rate  = std::max(0.01f, p.rate);
    const float ratio = juce::jlimit(kMinTimeRatio, kMaxTimeRatio, p.timeRatio);
    if (stretch == nullptr || src == nullptr || range.length() <= 0 || p.reverse
        || std::fabs(rate - 1.0f) >= 1.0e-3f || std::fabs(ratio - 1.0f) <= 1.0e-3f)
        return h;
    h.stretched   = true;
    h.ratio       = (double) ratio;
    h.pitch       = pitchRatio(p.own);
    h.holdSamples = (int) std::lround((double) std::max(0.0f, p.holdMs) * juce::jlimit(0.0f, 1.0f, p.strength) * 0.001 * sr);
    return h;
}

void SlicePlayer::primeAhead(const juce::AudioBuffer<float>* src, SliceRange range, const SliceParams& p, int samplesAhead, int blockLen) noexcept
{
    if (src == nullptr || stretch == nullptr) return;
    range.start = juce::jlimit(0, src->getNumSamples(), range.start);
    range.end   = juce::jlimit(range.start, src->getNumSamples(), range.end);
    const auto hit = stretchHitFor(src, range, p);
    if (! hit.stretched || src->getNumChannels() <= 0) return;

    const AheadKey key { src, range.start, range.end, hit.holdSamples, hit.ratio, hit.pitch };
    const bool steady = key.src == lastAhead.src && key.start == lastAhead.start && key.end == lastAhead.end
                     && key.startAge == lastAhead.startAge && key.ratio == lastAhead.ratio && key.pitch == lastAhead.pitch;
    lastAhead = key;
    const int callsLeft = std::max(1, (samplesAhead + std::max(1, blockLen) - 1) / std::max(1, blockLen));

    // The stretcher already priming this hit, else (only for settings that held still, and not on the last call, which would
    // just move the trigger's work a block earlier) a fresh one: a stale pending prime's stretcher first, then any no voice holds.
    bool used[kStretchers] = {};
    for (const auto& o : voices)
        if (o.active && o.stretcher >= 0) used[o.stretcher] = true;
    int idx = -1;
    for (int i = 0; i < kStretchers && idx < 0; ++i)
        if (! used[i] && primeMatches(i, src, range, hit.ratio, hit.pitch, hit.holdSamples)) idx = i;
    if (idx < 0)
    {
        if (! steady || callsLeft <= 1) return;
        for (int i = 0; i < kStretchers && idx < 0; ++i)
            if (! used[i] && stretch->prime[(size_t) i].pending) idx = i;
        for (int i = 0; i < kStretchers && idx < 0; ++i)
            if (! used[i]) idx = i;
        if (idx < 0) return;
        beginPrime(idx, src, range, hit.ratio, hit.pitch, hit.holdSamples);
        stretch->prime[(size_t) idx].pending = true;
        return;   // the reset and seek are this call's work; the chunks start next call
    }

    // An even share of what is left per call until the hit, so the work never bunches into one block.
    const auto& pr = stretch->prime[(size_t) idx];
    const int chunksLeft = (pr.len - pr.outDone + kPrimeChunk - 1) / kPrimeChunk;
    advancePrime(idx, (chunksLeft + callsLeft - 1) / callsLeft);
}

bool SlicePlayer::primeMatches(int idx, const juce::AudioBuffer<float>* src, SliceRange range, double ratio, double pitch, int startAge) const noexcept
{
    const auto& pr = stretch->prime[(size_t) idx];
    return pr.pending && pr.src == src && pr.range.start == range.start && pr.range.end == range.end
        && pr.ratio == ratio && pr.pitch == pitch && pr.startAge == startAge;
}

bool SlicePlayer::inRange(const Voice& v) noexcept
{
    return v.pos >= (double) v.range.start && v.pos < (double) v.range.end;
}

float SlicePlayer::readBandLimited(const Voice& v, double pos, int channel, double speed) noexcept
{
    const int nch = v.src->getNumChannels();
    const float* d = v.src->getReadPointer(juce::jmin(channel, nch - 1));
    const auto& table = sincTable();

    // A low-pass at the source Nyquist / speed: the sinc stretched by the speed, over the source samples it covers. The
    // weights are normalised by their sum, so a constant reads as itself. Neighbours outside the slice repeat the edge sample.
    const double s     = std::min(speed, kMaxSincSpeed);
    const double reach = (double) kSincZeros * s;
    const int    lo    = (int) std::ceil(pos - reach), hi = (int) std::floor(pos + reach);
    double acc = 0.0, wsum = 0.0;
    for (int i = lo; i <= hi; ++i)
    {
        const double u = std::abs((double) i - pos) / s * (double) kSincRes;
        const int    k = (int) u;
        if (k >= kSincSize - 1) continue;
        const double f = u - (double) k;
        const double w = (double) table[(size_t) k] + f * (double) (table[(size_t) k + 1] - table[(size_t) k]);
        acc  += w * (double) d[juce::jlimit(v.range.start, v.range.end - 1, i)];
        wsum += w;
    }
    return wsum > 1.0e-9 ? (float) (acc / wsum) : 0.0f;
}

float SlicePlayer::readAt(const Voice& v, double pos, int channel) noexcept
{
    const double speed = std::fabs(v.step);
    if (speed > 1.0 + 1.0e-6) return readBandLimited(v, pos, channel, speed);

    const int nch = v.src->getNumChannels();
    const float* d = v.src->getReadPointer(juce::jmin(channel, nch - 1));

    // Catmull-Rom through the four samples around the position; neighbours outside the slice repeat the edge sample.
    const int   i0 = (int) std::floor(pos);
    const float f  = (float) (pos - (double) i0);
    auto at = [&](int i) { return d[juce::jlimit(v.range.start, v.range.end - 1, i)]; };
    const float y0 = at(i0 - 1), y1 = at(i0), y2 = at(i0 + 1), y3 = at(i0 + 2);
    return y1 + 0.5f * f * (y2 - y0 + f * (2.0f * y0 - 5.0f * y1 + 4.0f * y2 - y3 + f * (3.0f * (y1 - y2) + y3 - y0)));
}

void SlicePlayer::fetch(const juce::AudioBuffer<float>* src, SliceRange range, int ch, int from, int count, float* dest) noexcept
{
    // Zeros outside the slice: the stretcher reads past the slice end by about its latency, and the next slice's
    // audio there would be heard as pre-echo in the tail.
    const float* d = src->getReadPointer(juce::jmin(ch, src->getNumChannels() - 1));
    for (int i = 0; i < count; ++i)
    {
        const int s = from + i;
        dest[i] = (s >= range.start && s < range.end) ? d[s] : 0.0f;
    }
}

void SlicePlayer::beginPrime(int idx, const juce::AudioBuffer<float>* src, SliceRange range, double ratio, double pitch, int startAge) noexcept
{
    auto& st = stretch->st[(size_t) idx];
    auto& pr = stretch->prime[(size_t) idx];
    pr.src = src;  pr.range = range;  pr.ratio = ratio;  pr.pitch = pitch;  pr.startAge = startAge;
    pr.pending = false;
    pr.ready   = false;

    // The stretch at output time t is the source at t / ratio, so at startAge it is at startAge / ratio. As outputSeek does:
    // reset, seek over the input latency (a copy), and keep the surplus input that renders outputLatency of pre-roll.
    st.setTransposeFactor((float) pitch);
    const int total = std::min(st.outputSeekLength((float) (1.0 / ratio)), (int) stretch->in[0].size());
    pr.from    = range.start + (int) std::floor((double) startAge / ratio);
    pr.seekLen = std::min(st.inputLatency(), total);
    pr.surplus = total - pr.seekLen;
    pr.len     = std::min(st.outputLatency(), (int) stretch->preRoll[0][0].size());
    pr.outDone = pr.inDone = 0;
    st.reset();
    for (int c = 0; c < 2; ++c) fetch(src, range, c, pr.from, pr.seekLen, stretch->in[(size_t) c].data());
    const float* inCh[2] = { stretch->in[0].data(), stretch->in[1].data() };
    st.seek(inCh, pr.seekLen, pr.len > 0 ? (double) pr.surplus / (double) pr.len : 1.0);
}

void SlicePlayer::adoptPrime(Voice& v) noexcept
{
    if (v.primed || v.stretcher < 0) return;
    const auto& pr = stretch->prime[(size_t) v.stretcher];
    if (! pr.ready) return;
    v.inPos      = pr.from + pr.seekLen + pr.surplus;
    v.inAcc      = (double) v.inPos;
    v.overlayPos = 0;
    v.primed     = true;
}

void SlicePlayer::advancePrime(int idx, int maxChunks) noexcept
{
    auto& st = stretch->st[(size_t) idx];
    auto& pr = stretch->prime[(size_t) idx];
    auto& roll = stretch->preRoll[(size_t) idx];
    if (pr.ready || pr.src == nullptr) return;

    // Render the pre-roll in fixed chunks; each chunk's input is its share of the surplus, error-diffused from the fixed partition.
    for (int k = 0; k < maxChunks && pr.outDone < pr.len; ++k)
    {
        const int nOut = std::min(kPrimeChunk, pr.len - pr.outDone);
        const int inTo = (int) std::lround((double) pr.surplus * (double) (pr.outDone + nOut) / (double) pr.len);
        const int nIn  = std::max(0, std::min(inTo - pr.inDone, (int) stretch->in[0].size()));
        for (int c = 0; c < 2; ++c) fetch(pr.src, pr.range, c, pr.from + pr.seekLen + pr.inDone, nIn, stretch->in[(size_t) c].data());
        const float* inCh[2] = { stretch->in[0].data(), stretch->in[1].data() };
        float* outCh[2]      = { roll[0].data() + pr.outDone, roll[1].data() + pr.outDone };
        st.process(inCh, nIn, outCh, nOut);
        pr.inDone  += nIn;
        pr.outDone += nOut;
    }
    if (pr.outDone < pr.len) return;

    // Done: the overlay is the pre-roll reversed and negated ("put the thing down, flip it and reverse it" in outputSeek),
    // added to the first outputLatency samples the stretcher renders from here.
    for (auto& ch : roll)
    {
        std::reverse(ch.begin(), ch.begin() + pr.len);
        for (int i = 0; i < pr.len; ++i) ch[(size_t) i] = -ch[(size_t) i];
    }
    pr.ready = true;
}

void SlicePlayer::render(juce::AudioBuffer<float>& out, int n) noexcept
{
    if (out.getNumChannels() <= 0) return;

    // Each voice runs the block in chunks no larger than the prepared size (the stretch scratch is sized by it).
    for (auto& v : voices)
    {
        for (int done = 0, len = 0; done < n && v.active; done += len)
        {
            len = std::min(maxBlock, n - done);
            // A dry head: the prime runs a share of its chunks in each block of the hold, enough to finish by its end, and
            // whatever is left is done when the hold ends (a chunk never runs past the end of the hold unprimed).
            if (v.stretcher >= 0 && ! v.primed)
            {
                if (v.age >= v.holdSamples)
                    advancePrime(v.stretcher, std::numeric_limits<int>::max());
                else
                {
                    const auto& pr = stretch->prime[(size_t) v.stretcher];
                    const int chunksLeft = (pr.len - pr.outDone + kPrimeChunk - 1) / kPrimeChunk;
                    const int blocksLeft = std::max(1, (v.holdSamples - v.age + n - 1) / std::max(1, n));
                    advancePrime(v.stretcher, (chunksLeft + blocksLeft - 1) / blocksLeft);
                    len = std::min(len, v.holdSamples - v.age);
                }
                adoptPrime(v);
            }
            if (v.stretcher >= 0) renderStretched(v, out, done, len);
            else                  renderNative(v, out, done, len);
        }
    }
    for (auto& pv : preVoices)
        if (pv.active) renderNative(pv, out, 0, n);
}

void SlicePlayer::renderNative(Voice& v, juce::AudioBuffer<float>& out, int offset, int n) noexcept
{
    const int nOut = out.getNumChannels();
    const int nSrc = v.src->getNumChannels();
    const int nc   = std::min(nOut, 2);

    for (int i = 0; i < n && v.active; ++i)
    {
        // A slice plays through its range once and ends when it leaves it.
        if (! inRange(v)) { v.active = false; break; }

        // Fade-in from the start, fade-out over the last samples of the slice (in playback order).
        float env = std::min(1.0f, (float) (v.age + 1) / (float) v.fadeInLen);
        if (v.swell) env *= env;
        env *= hitEnvelope(v.hitLen, v.own, v.envInExp, v.envOutExp, v.age);
        const double remaining = v.step > 0.0 ? (double) v.range.end - v.pos : v.pos - (double) v.range.start + 1.0;
        env *= std::min(1.0f, (float) ((int) (remaining / std::fabs(v.step)) + 1) / (float) v.fadeOutLen);
        if (v.fading)
        {
            v.cutGain -= v.cutStep;
            if (v.cutGain <= 0.0f) { v.active = false; break; }
        }

        float frame[2] = { 0.0f, 0.0f };
        for (int ch = 0; ch < nc; ++ch)
        {
            frame[ch] = read(v, nSrc == 1 ? 0 : ch);
        }
        emit(v, out, offset + i, frame, nc, v.gain * env * v.cutGain);
        for (int ch = 2; ch < nOut; ++ch)   // outputs beyond a stereo pair get the plain source
            out.getWritePointer(ch)[offset + i] += v.gain * env * v.cutGain * read(v, nSrc == 1 ? 0 : ch);

        v.pos += v.step;
        ++v.age;
    }
}

void SlicePlayer::renderStretched(Voice& v, juce::AudioBuffer<float>& out, int offset, int n) noexcept
{
    const int nOut = out.getNumChannels();
    auto& st = stretch->st[(size_t) v.stretcher];
    const int nn = std::min(n, v.total - v.age);   // the voice ends at its stretched length
    if (nn <= 0) { v.active = false; return; }

    // Phase 1: the stretch's share of this chunk: from startAge on (all of it once primed and past the hold, none before).
    const int firstStr = v.primed ? juce::jlimit(0, nn, v.startAge - v.age) : nn;
    const int nStr     = nn - firstStr;
    if (nStr > 0)
    {
        // Source samples to feed for nStr output samples: nStr / ratio, error-diffused so the position never drifts.
        v.inAcc += (double) nStr / v.ratio;
        const int nIn = std::max(0, std::min((int) std::lround(v.inAcc) - v.inPos, (int) stretch->in[0].size()));
        for (int c = 0; c < 2; ++c) fetch(v, c, v.inPos, nIn, stretch->in[(size_t) c].data());
        const float* inCh[2] = { stretch->in[0].data(), stretch->in[1].data() };
        float* outCh[2]      = { stretch->out[0].data(), stretch->out[1].data() };
        st.process(inCh, nIn, outCh, nStr);
        v.inPos += nIn;

        // The prime's overlay over the first outputLatency samples (what outputSeek's addOutput would have put there).
        const auto& pr   = stretch->prime[(size_t) v.stretcher];
        const auto& roll = stretch->preRoll[(size_t) v.stretcher];
        for (int i = 0; i < nStr && v.overlayPos < pr.len; ++i, ++v.overlayPos)
            for (int c = 0; c < 2; ++c)
                stretch->out[(size_t) c][(size_t) i] += roll[(size_t) c][(size_t) v.overlayPos];
    }

    // Phase 2: mix the dry head and the stretch, then the slice envelope and the cut fade.
    const int nSrc = v.src->getNumChannels();
    const int chunkStartAge = v.age;
    for (int i = 0; i < nn; ++i)
    {
        const int age = chunkStartAge + i;
        float dryW = 1.0f;
        if (v.primed && age >= v.startAge)
            dryW = (v.xfSamples > 0 && age < v.startAge + v.xfSamples) ? 1.0f - (float) (age - v.startAge) / (float) v.xfSamples : 0.0f;

        float env = std::min(1.0f, (float) (age + 1) / (float) v.fadeInLen);
        env      *= std::min(1.0f, (float) (v.total - age) / (float) v.fadeOutLen);
        env      *= hitEnvelope(v.hitLen, v.own, v.envInExp, v.envOutExp, age);
        if (v.fading)
        {
            v.cutGain -= v.cutStep;
            if (v.cutGain <= 0.0f) { v.active = false; break; }
        }

        // The dry head reads the source at the pitch rate (linear interpolation), so it matches the transposed stretch.
        const double headPos = (double) v.range.start + (double) age * v.pitch;
        const int h0 = (int) std::floor(headPos);
        const float hf = (float) (headPos - (double) h0);
        float frame[2] = { 0.0f, 0.0f };
        const int nc = std::min(nOut, 2);
        for (int ch = 0; ch < nc; ++ch)
        {
            const float* d = v.src->getReadPointer(nSrc == 1 ? 0 : juce::jmin(ch, nSrc - 1));
            const float dry = (dryW > 0.0f && h0 >= v.range.start && h0 + 1 < v.range.end) ? d[h0] + hf * (d[h0 + 1] - d[h0]) : 0.0f;
            const float str = i >= firstStr ? stretch->out[(size_t) juce::jmin(ch, 1)][(size_t) (i - firstStr)] : 0.0f;
            frame[ch] = dryW * dry + (1.0f - dryW) * str;
        }
        v.age = age;   // emit() reads the voice's age for the envelopes
        emit(v, out, offset + i, frame, nc, v.gain * env * v.cutGain);
        for (int ch = 2; ch < nOut; ++ch)
            out.getWritePointer(ch)[offset + i] += v.gain * env * v.cutGain * (i >= firstStr ? stretch->out[1][(size_t) (i - firstStr)] : 0.0f);
    }
    v.age = chunkStartAge;
    v.age += nn;
    if (v.age >= v.total) v.active = false;
}

} // namespace mu_tilate
