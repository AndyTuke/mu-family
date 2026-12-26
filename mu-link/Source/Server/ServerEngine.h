#pragma once

#include "Link/MuLinkProtocol.h"
#include "Link/AudioRing.h"
#include "../Ipc/MuLinkServerMemory.h"
#include "../Clock/TransportClock.h"
#include "../Clock/ClockLock.h"
#include "../Clock/MidiClockEstimator.h"
#include "Audio/FX/Algorithms/EqInsert.h"   // mu-core: shared 3-band EQ insert (per-client strip)
#include "Audio/InsertProcessor.h"      // mu-core: full insert-FX rack (two master-bus inserts)
#include "Audio/MeterHold.h"           // mu-core: the largest peak since a meter last looked

#include <algorithm>
#include <cassert>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

// ServerEngine — the mu-link real-time core, independent of any audio backend so it can
// be unit-tested headless (juce_core only). The device-owning AudioServer feeds it the
// hardware callback's output buffer; everything sacred — the master clock, the transport
// publish, the lock-free summing, the MIDI-clock pulse math — lives here.
//
// Per block (design §3): publish the start-of-block TransportBlock (clients render the
// next block ahead against it), sum every active client's ring into the master output
// (a short ring read is an underrun → that client contributes silence for the missing
// tail, never a click on the master), then advance the clock by the block length.
namespace mu_link
{

// The master clock's tempo + transport source. Internal = mu-link is master (user tempo +
// play button); ExternalMidi = mu-link slaves to incoming MIDI clock (L7).
enum class ClockSource { Internal, ExternalMidi };

struct BlockStats
{
    int           activeClients     = 0;
    int           underrunFrames    = 0;   // summed missing frames across clients this block
    int           reapedClients     = 0;   // slots reaped this block (died without detaching)
    std::uint64_t midiPulsesInBlock = 0;   // 24-ppqn pulses crossed during this block

    // Frame offset within the block of each pulse crossed, for sample-accurate clock out. Only the
    // first 64 are stored (enough for 300 BPM at a 16384-frame block); any more belong at the block end.
    static constexpr int kMaxPulseOffsets = 64;
    int pulseOffsets[kMaxPulseOffsets] {};
    int numPulseOffsets = 0;

    // MIDI transport bytes for clock out, due at the block's first frame before its pulses:
    // FA F8 (Start + the beat-0 pulse), F2 lsb msb FB F8 (Song Position + Continue + that pulse), or FC (Stop).
    std::uint8_t transportBytes[5] {};
    int numTransportBytes = 0;
};

// Master safety soft-clip. Bit-exact below the knee (~ -0.9 dBFS) and C1-continuous into a
// tanh knee that asymptotes to ±1.0, so the summed bus can NEVER hard-clip the device no
// matter how hot a client — or the sum of several — gets. The knee sits just below full
// scale so normal-level program material (a single instrument near 0 dBFS) passes through
// untouched; it only shapes genuine overs (e.g. several hot clients summed). A 0.8 knee
// (-1.9 dBFS) was low enough to colour even one moderately-hot instrument → subtle harmonic
// distortion; 0.9 keeps single-source playback transparent while still guaranteeing the cap.
inline float masterSoftClip(float x) noexcept
{
    constexpr float t = 0.9f;                       // knee start; below this is unchanged
    const float a = std::fabs(x);
    if (a <= t) return x;
    const float shaped = t + (1.0f - t) * std::tanh((a - t) / (1.0f - t));
    return x < 0.0f ? -shaped : shaped;
}

class ServerEngine
{
public:
    ServerEngine()
    {
        // Mixer defaults (set once; survive device/SR changes via prepare()).
        for (int i = 0; i < kMaxClients; ++i)
        {
            clientGain[i].store(1.0f, std::memory_order_relaxed);
            clientPan [i].store(0.0f, std::memory_order_relaxed);
            clientMute[i].store(0,    std::memory_order_relaxed);
            clientSolo[i].store(0,    std::memory_order_relaxed);
            for (int b = 0; b < kEqBands; ++b)
                clientEqParam[i][b].store(0.5f, std::memory_order_relaxed);   // 0.5 = flat (0 dB)
            clientEqActive[i].store(0u, std::memory_order_relaxed);           // flat → EQ skipped
        }
        eqVp.insertAlgo = 6;   // mu-core insert algo 6 = 3-Band EQ
    }

    // Bind the shared memory the server published into (server-owned). Must outlive the
    // engine. Pass nullptr to run the clock/summing with no IPC (degenerate; tests only).
    void attachMemory(MuLinkServerMemory* sharedMem) noexcept { mem = sharedMem; }

    // ─── Per-client mixer (message thread sets, audio thread reads) ──────────────
    // All slot-indexed accessors guard the index — an out-of-range slot is a no-op (read
    // returns a neutral default) rather than an out-of-bounds atomic-array access.
    static bool validSlot(int slot) noexcept { return slot >= 0 && slot < kMaxClients; }

    void setClientGain(int slot, float linearGain) noexcept { if (validSlot(slot)) clientGain[slot].store(linearGain, std::memory_order_relaxed); }
    void setClientPan (int slot, float pan)         noexcept { if (validSlot(slot)) clientPan[slot].store(std::clamp(pan, -1.0f, 1.0f), std::memory_order_relaxed); }
    void setClientMute(int slot, bool muted)        noexcept { if (validSlot(slot)) clientMute[slot].store(muted ? 1u : 0u, std::memory_order_relaxed); }
    void setClientSolo(int slot, bool soloed)       noexcept { if (validSlot(slot)) clientSolo[slot].store(soloed ? 1u : 0u, std::memory_order_relaxed); }
    void setMasterGain(float linearGain)            noexcept { masterGainLevel.store(linearGain, std::memory_order_relaxed); }

    float clientGainValue(int slot) const noexcept { return validSlot(slot) ? clientGain[slot].load(std::memory_order_relaxed) : 1.0f; }
    float clientPanValue (int slot) const noexcept { return validSlot(slot) ? clientPan[slot].load(std::memory_order_relaxed) : 0.0f; }
    bool  clientMuted    (int slot) const noexcept { return validSlot(slot) && clientMute[slot].load(std::memory_order_relaxed) != 0; }
    bool  clientSoloed   (int slot) const noexcept { return validSlot(slot) && clientSolo[slot].load(std::memory_order_relaxed) != 0; }
    float masterGainValue()         const noexcept { return masterGainLevel.load(std::memory_order_relaxed); }

    // Per-client 3-band EQ insert. `band` 0..3 = Low / Mid / Mid-Hz / High; `norm01` is the
    // normalised knob value (0.5 = flat / 0 dB). A strip whose Low/Mid/High are all centred
    // is flat → the audio thread skips the EQ entirely (bit-exact passthrough, zero CPU);
    // Mid-Hz alone never changes flatness, so it doesn't arm the EQ.
    static constexpr int kEqBands = 4;
    void setClientEqParam(int slot, int band, float norm01) noexcept
    {
        if (! validSlot(slot) || band < 0 || band >= kEqBands) return;
        clientEqParam[slot][band].store(std::clamp(norm01, 0.0f, 1.0f), std::memory_order_relaxed);
        auto centred = [this, slot](int b)
        { return std::fabs(clientEqParam[slot][b].load(std::memory_order_relaxed) - 0.5f) < 1.0e-4f; };
        const bool flat = centred(0) && centred(1) && centred(3);
        clientEqActive[slot].store(flat ? 0u : 1u, std::memory_order_relaxed);
    }
    float clientEqValue(int slot, int band) const noexcept
    {
        return (validSlot(slot) && band >= 0 && band < kEqBands)
             ? clientEqParam[slot][band].load(std::memory_order_relaxed) : 0.5f;
    }

    // Two master-bus insert effects (like mu-clid / mu-tant's master inserts). `which` 0/1.
    // `algo` is the mu-core insert algorithm index (0 = None → bypassed). Params are the four
    // normalised 0..1 insert slots (de-normalised per-algo inside InsertProcessor).
    static constexpr int kMasterInserts = 2;
    void setMasterInsertAlgo(int which, int algo) noexcept
    {
        if (which < 0 || which >= kMasterInserts) return;
        masterInsAlgo[which].store(juce::jlimit(0, InsertProcessor::kNumInsertAlgos - 1, algo), std::memory_order_relaxed);
    }
    void setMasterInsertParam(int which, int slot, float norm01) noexcept
    {
        if (which < 0 || which >= kMasterInserts || slot < 0 || slot >= VoiceParams::kInsertSlotCount) return;
        masterInsParam[which][slot].store(std::clamp(norm01, 0.0f, 1.0f), std::memory_order_relaxed);
    }
    int   masterInsertAlgo(int which) const noexcept
    { return (which >= 0 && which < kMasterInserts) ? masterInsAlgo[which].load(std::memory_order_relaxed) : 0; }
    float masterInsertParam(int which, int slot) const noexcept
    {
        return (which >= 0 && which < kMasterInserts && slot >= 0 && slot < VoiceParams::kInsertSlotCount)
             ? masterInsParam[which][slot].load(std::memory_order_relaxed) : 0.0f;
    }

    // Message-thread setup before streaming. Sizes the de-interleave scratch to the
    // device block + max channels; primes the clock at the device sample rate.
    void prepare(double sampleRate, int maxBlockSize, double tempoBpm)
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        // A re-prepare (device or MIDI-out change mid-session) keeps the song position.
        const double keepBeats = clock.beats();
        clock.prepare(sr, tempoBpm);
        if (tempoBpm > 0.0) tempoRequest.store(tempoBpm, std::memory_order_relaxed);
        if (preparedOnce)
        {
            clock.locate(keepBeats);
            wasPlaying = false;   // a new port / device gets Song Position + Continue on the next block
        }
        preparedOnce = true;
        maxBlockFrames = std::max(1, maxBlockSize);
        scratch.assign((std::size_t) kMaxChannels * (std::size_t) maxBlockFrames, 0.0f);
        // Per-client EQ DSP + de-interleave scratch (only used when a strip's EQ is armed).
        for (int i = 0; i < kMaxClients; ++i)
            clientEqInsert[i].prepare(sr, maxBlockFrames);
        eqScratch.setSize(kMaxChannels, maxBlockFrames, false, false, true);
        eqScratch.clear();
        for (auto& mi : masterInsert) mi.prepare(sr, maxBlockFrames);
        for (auto& p : clientPeakLevel)  p.store(0.0f, std::memory_order_relaxed);
        for (auto& p : clientPeakLevelL) p.store(0.0f, std::memory_order_relaxed);
        for (auto& p : clientPeakLevelR) p.store(0.0f, std::memory_order_relaxed);
        masterPeakLevel.store(0.0f, std::memory_order_relaxed);
        masterPeakLevelL.store(0.0f, std::memory_order_relaxed);
        masterPeakLevelR.store(0.0f, std::memory_order_relaxed);
        for (auto& h : clientHold) h.clear();
        masterHold.clear();

        // A live client bumps its heartbeat every render-loop pass (sub-millisecond); if a
        // slot's heartbeat is frozen for this many frames it has died without detaching and
        // is reaped. 2 s is far longer than any scheduling hiccup, so no false positives.
        reapThresholdFrames = (std::uint64_t) (2.0 * sr);

        // External-MIDI stall: if no new clock pulse arrives for this many frames the source
        // has gone silent without a Stop (e.g. cable pulled) — treat the clock as lost. 0.5 s
        // is > 4 pulse periods even at the 20 BPM floor, so a live clock never trips it.
        extStaleThresholdFrames = (std::uint64_t) (0.5 * sr);
        dropFadeFrames = juce::jmax(1, juce::roundToInt(sr * 128.0 / 48000.0));
        for (int i = 0; i < kMaxClients; ++i)
        {
            dropLeft[i] = backFade[i] = 0;
            for (int c = 0; c < 2; ++c) lastOut[i][c] = dropFrom[i][c] = 0.0f;   // the device restarted: nothing to fade from
        }
        lastExtPulseCount = 0; extStaleFrames = 0;
        for (int i = 0; i < kMaxClients; ++i) { lastHeartbeat[i] = 0; staleFrames[i] = 0; }
    }

    // Message thread: requests the audio thread applies at the next block start (internal clock).
    void setTempo(double bpm) noexcept   { if (bpm > 0.0) tempoRequest.store(bpm, std::memory_order_relaxed); }
    void setPlaying(bool playing) noexcept { playRequest.store(playing, std::memory_order_relaxed); }
    // Message thread: the rewind happens at the next block start, on the audio thread.
    void rewind() noexcept               { rewindRequest.store(true, std::memory_order_release); }

    const TransportClock& transportClock() const noexcept { return clock; }

    // Clock source (message thread sets, audio thread reads). In ExternalMidi mode the
    // engine follows the attached MidiClockEstimator each block instead of the user tempo.
    void        setClockSource(ClockSource s) noexcept { clockSource.store(s, std::memory_order_relaxed); }
    ClockSource clockSourceMode()       const noexcept { return clockSource.load(std::memory_order_relaxed); }
    void        attachMidiClock(MidiClockEstimator* e) noexcept { midiClock = e; }


    // Sync offset in ms (message thread sets, audio thread reads): the master plays this much earlier
    // than the external clock says. Applied by the phase servo.
    void setSyncOffsetMs(int ms) noexcept { syncOffset.store(ms, std::memory_order_relaxed); }
    int  syncOffsetMs()    const noexcept { return syncOffset.load(std::memory_order_relaxed); }

    // The servo's remaining phase error in beats (absolute) and whether it counts as drifting, for
    // the clock lamp. Written by the audio thread each block; 0 / false while not servoing.
    float externalPhaseErrorBeats() const noexcept { return phaseErrorBeats.load(std::memory_order_relaxed); }
    bool  externalDrifting()        const noexcept { return clockDrifting.load(std::memory_order_relaxed) != 0u; }

    // Latest per-block peak (linear, 0–1) for metering. Per active client and the summed
    // master; the GUI reads these on the message thread and applies its own ballistics.
    float clientPeak(int slot) const noexcept { return validSlot(slot) ? clientPeakLevel[slot].load(std::memory_order_relaxed) : 0.0f; }
    float masterPeak()         const noexcept { return masterPeakLevel.load(std::memory_order_relaxed); }
    // The peak atomics themselves, for a meter that polls them (the mixer strips' VU). Read-only: the
    // GUI must not write the engine's meter. A slot outside 0 .. kMaxClients - 1 is a caller bug.
    const std::atomic<float>& clientPeakMeter(int slot) const noexcept
    {
        assert(validSlot(slot));
        return clientPeakLevel[slot];
    }
    const std::atomic<float>& masterPeakMeter() const noexcept { return masterPeakLevel; }
    // The left / right peaks behind the stereo meters (the combined peak above is the larger of the two).
    const std::atomic<float>& clientPeakMeterL(int slot) const noexcept { assert(validSlot(slot)); return clientPeakLevelL[slot]; }
    const std::atomic<float>& clientPeakMeterR(int slot) const noexcept { assert(validSlot(slot)); return clientPeakLevelR[slot]; }
    const std::atomic<float>& masterPeakMeterL() const noexcept { return masterPeakLevelL; }
    const std::atomic<float>& masterPeakMeterR() const noexcept { return masterPeakLevelR; }
    // What the mixer strips' meters read: the largest peak since their last frame, so nothing between two frames is missed.
    mu_audio::MeterHold& clientMeterHold(int slot) noexcept { assert(validSlot(slot)); return clientHold[slot]; }
    mu_audio::MeterHold& masterMeterHold() noexcept { return masterHold; }

    // The hardware device's output latency in frames (any thread; published to every client in the
    // transport so MIDI can be timed to land with the audio). 0 = unknown.
    void setOutputLatencyFrames(int frames) noexcept { outputLatency.store(frames, std::memory_order_relaxed); }

    // Ask client `slot` to keep its ring filled `frames` ahead (0 = its own default). Any thread.
    void requestClientDepth(int slot, int frames) noexcept
    {
        if (mem != nullptr && slot >= 0 && slot < kMaxClients)
            mem->registry().slots[slot].requestedDepthFrames.store((std::uint32_t) juce::jmax(0, frames), std::memory_order_relaxed);
    }

    // Cumulative frames client `slot`'s ring was short by since it attached (UI poll).
    std::uint64_t clientUnderrunFrames(int slot) const noexcept
    {
        return (mem != nullptr && slot >= 0 && slot < kMaxClients)
                   ? mem->registry().slots[slot].underrunFrames.load(std::memory_order_relaxed) : 0;
    }

    // Render one block into `output` (per-channel device buffers, numChannels ≤ kMaxChannels).
    // Audio-thread, lock-free, no allocation. Returns per-block stats for logging/metering.
    BlockStats renderBlock(float* const* output, int numChannels, int numFrames) noexcept
    {
        const int chans = std::min(numChannels, kMaxChannels);

        // Clear the master, then sum each active client into it.
        for (int ch = 0; ch < numChannels; ++ch)
            std::fill(output[ch], output[ch] + numFrames, 0.0f);

        BlockStats stats;

        // External MIDI clock (slave): follow the smoothed tempo + transport BEFORE we
        // publish/advance, so the master rides the external clock yet stays sample-accurate
        // (the frame counter is still the timebase; only its tempo tracks the estimate).
        const bool external = clockSource.load(std::memory_order_relaxed) == ClockSource::ExternalMidi && midiClock != nullptr;
        if (! external && midiClock != nullptr)
        {
            // Internal clock: a Start or Song Position arriving now is not ours to act on. Drop it, so switching to
            // External later does not fire a stale rewind or locate on its first block.
            double ignored = 0.0;
            midiClock->consumeLocate(ignored);
            midiClock->consumeReset();
        }
        if (external)
        {
            // Read the run state first (acquire): a Start / Song Position that set it is then
            // guaranteed visible to the consumes below, so it lands in this block, not the next.
            const bool extRunning = midiClock->isRunning();
            // The estimator keeps only the later of a locate and a Start, so the order here is free.
            if (double located = 0.0; midiClock->consumeLocate(located))
                clock.locate(located);
            if (midiClock->consumeReset())
            {
                clock.rewind();
                rewoundInBlock = true;
            }

            // Stall watchdog: track whether the pulse count is still advancing. A source that
            // stopped sending 0xF8 without a 0xFC freezes it → treat the clock as lost (stop)
            // instead of coasting forever at the last tempo.
            const std::uint64_t pc = midiClock->pulseCount();
            if (pc != lastExtPulseCount) { lastExtPulseCount = pc; extStaleFrames = 0; }
            else                         { extStaleFrames += (std::uint64_t) numFrames; }
            const bool extAlive = extStaleFrames <= extStaleThresholdFrames;

            const double extBpm = midiClock->bpm();
            if (extBpm > 0.0 && extAlive)
                clock.setTempo(extBpm);
            clock.setPlaying(extRunning && extAlive);

            // Phase servo: the tempo estimate only fixes the RATE, so alone the grid keeps whatever
            // offset it started with and creeps with estimate noise and clock differences. The
            // master's clock count is its position: slew the frame-clock beat toward it. The last
            // clock is on average half a pulse old when read, so aim half a pulse past it. The step
            // per block is capped well under the beat the block advances, so the beat stays monotone.
            const std::int64_t songPulse = midiClock->songPulse();
            bool servoed = false;
            if (extRunning && extAlive && extBpm > 0.0 && songPulse >= 0 && clock.isPlaying() && ! rewoundInBlock)
            {
                servoed = true;
                // The sync offset moves the grid the master aims at: it plays that many ms earlier than
                // the incoming clock says (positive = earlier), as the plugins' transport does. The
                // servo slews to the shifted grid, so a change never jumps the beat.
                const double offsetBeats = (double) syncOffset.load(std::memory_order_relaxed) * clock.tempo() / 60000.0;
                const double target = ((double) songPulse + 0.5) / 24.0 + offsetBeats;
                const double err    = target - clock.beats();
                const double gain = 1.0 - std::exp(-(double) numFrames / (kPhaseServoSeconds * sr));
                // The first servoed block after a Start applies the offset in one locate (as the plugins
                // do) instead of closing it at the slew's 10% per block. Any later offset change slews.
                const bool firstBlock = ! servoActive;
                const bool applyOffsetNow = firstBlock && offsetBeats != 0.0;
                // The error against the grid the servo was already on: a newly applied offset moves the
                // target by up to a beat (250 ms at 240 BPM), which must slew, not trip the missed-locate
                // jump. The part of an offset change the slew has not yet closed stays in offsetPendingBeats.
                if (! firstBlock) offsetPendingBeats += offsetBeats - lastOffsetBeats;
                const double errBeforeOffset = err - (firstBlock ? offsetBeats : offsetPendingBeats);
                // The error for the lamp: the clock count arrives in whole pulses, so the raw error
                // saws through about +/- half a pulse even on a perfect lock. A one-pole average at
                // the servo's own time constant keeps what is really off the grid and drops that saw.
                // An offset applied by the first-block locate is intended, so it does not flash the lamp.
                const bool missedLocate = std::abs(errBeforeOffset) > 1.0;
                const bool jump = missedLocate || applyOffsetNow;
                const double lampErr = firstBlock ? errBeforeOffset : err;
                errorAverage = jump ? lampErr : errorAverage + gain * (lampErr - errorAverage);
                servoDrifting = nextDriftingState(servoDrifting, std::abs(errorAverage));
                phaseErrorBeats.store((float) std::abs(errorAverage), std::memory_order_relaxed);
                clockDrifting.store(servoDrifting ? 1u : 0u, std::memory_order_relaxed);
                if (jump)
                {
                    // Far off (a missed locate) or applying the offset: jump. The lamp state just published
                    // keeps its flash for this block; the average restarts so it does not stay Drifting for
                    // seconds after a jump that already re-aligned the grid. Pulses the jump crosses are not
                    // counted in BlockStats or MIDI clock out (a deliberate choice, same as the slew's).
                    clock.locate(target);
                    errorAverage       = 0.0;
                    offsetPendingBeats = 0.0;
                }
                else
                {
                    const double blockBeats = clock.tempo() / 60.0 * (double) numFrames / sr;
                    const double step = std::clamp(gain * err, -0.1 * blockBeats, 0.1 * blockBeats);
                    clock.nudge(step);
                    // The slew closes the pending offset change from whichever side it came.
                    if (offsetPendingBeats > 0.0 && step > 0.0)      offsetPendingBeats = std::max(0.0, offsetPendingBeats - step);
                    else if (offsetPendingBeats < 0.0 && step < 0.0) offsetPendingBeats = std::min(0.0, offsetPendingBeats - step);
                }
                lastOffsetBeats = offsetBeats;
                servoActive     = true;
            }
            if (! servoed)
            {
                // Not servoing (stopped, waiting for the first clock, or lost): nothing is off its grid.
                clearServoState();
            }
        }
        else
        {
            // Not following an external clock (the source was switched away): drop its servo state and the lamp.
            clearServoState();
            // Internal master: the UI's play / tempo requests, applied once per block so the whole
            // block (snapshot, transport out, advance) sees one state.
            clock.setTempo(tempoRequest.load(std::memory_order_relaxed));
            clock.setPlaying(playRequest.load(std::memory_order_relaxed));
        }

        // A rewind from the UI lands here, between blocks.
        if (rewindRequest.exchange(false, std::memory_order_acq_rel))
        {
            clock.rewind();
            rewoundInBlock = true;
        }

        // MIDI transport out for this block's play-state change, decided before the snapshot so
        // clients and outboard gear restart on the same beat. A start from the top (or a rewind
        // while playing) is Start + the beat-0 pulse. A resume elsewhere first moves the clock back
        // to the sixteenth it is in (MIDI's resolution; a sub-sixteenth step while stopped is
        // inaudible), then sends Song Position + Continue + that sixteenth's pulse. Positions past
        // sixteenth 16383 (beat ~4096) can't be expressed in MIDI and are clamped.
        const bool playingNow = clock.isPlaying();
        if (playingNow && (! wasPlaying || rewoundInBlock))
        {
            if (clock.beats() <= 0.0)
            {
                stats.transportBytes[stats.numTransportBytes++] = 0xFA;
                stats.transportBytes[stats.numTransportBytes++] = 0xF8;
            }
            else
            {
                const double snapped    = std::floor(clock.beats() * 4.0 + 1.0e-9);
                const int    sixteenths = (int) std::clamp(snapped, 0.0, 16383.0);   // MIDI's limit (bytes only)
                clock.locate(snapped / 4.0);
                stats.transportBytes[stats.numTransportBytes++] = 0xF2;
                stats.transportBytes[stats.numTransportBytes++] = (std::uint8_t) (sixteenths & 0x7F);
                stats.transportBytes[stats.numTransportBytes++] = (std::uint8_t) (sixteenths >> 7);
                stats.transportBytes[stats.numTransportBytes++] = 0xFB;
                stats.transportBytes[stats.numTransportBytes++] = 0xF8;
            }
        }
        else if (! playingNow && wasPlaying)
        {
            stats.transportBytes[stats.numTransportBytes++] = 0xFC;
        }
        wasPlaying     = playingNow;
        rewoundInBlock = false;

        // Publish the start-of-block transport so clients align the block they render ahead.
        if (mem != nullptr)
            writeTransport(mem->transport(), snapshot((std::uint32_t) numFrames));

        if (mem != nullptr)
        {
            auto& reg = mem->registry();

            // Solo: if any active client is soloed, only soloed clients are audible.
            bool anySolo = false;
            for (int s = 0; s < kMaxClients; ++s)
                if (reg.slots[s].active.load(std::memory_order_acquire) != 0
                    && clientSolo[s].load(std::memory_order_relaxed) != 0)
                { anySolo = true; break; }

            for (int slot = 0; slot < kMaxClients; ++slot)
            {
                if (reg.slots[slot].active.load(std::memory_order_acquire) == 0)
                {
                    clientPeakLevel[slot].store(0.0f, std::memory_order_relaxed);   // freed slot meter falls
                    clientPeakLevelL[slot].store(0.0f, std::memory_order_relaxed);
                    clientPeakLevelR[slot].store(0.0f, std::memory_order_relaxed);
                    clientHold[slot].clear();
                    lastHeartbeat[slot] = 0;
                    staleFrames[slot]   = 0;
                    clientEqWasOn[slot] = false;   // the next tenant's first armed block resets the EQ state
                    if (stripPrimed[slot]) startDropFade(slot);
                    stripPrimed[slot]   = false;   // and its strip starts at its own settings
                    backFade[slot]      = dropFadeFrames;   // whoever attaches next fades in
                    addDropFade(slot, output, chans, 0, numFrames);
                    // Drop what the previous tenant left unread: a client claims a slot only once its ring
                    // is empty, so the next tenant never plays the last one's audio. We are the consumer,
                    // so moving readPos is ours to do. The cursor is taken BEFORE re-checking the slot is
                    // still free, so a client that claims it meanwhile and starts writing loses nothing:
                    // its frames come after the cursor.
                    AudioRingView idleRing = mem->ring(slot);
                    const std::uint32_t cursor = idleRing.writeCursor();
                    if (reg.slots[slot].active.load(std::memory_order_acquire) == 0)
                        idleRing.discardTo(cursor);
                    continue;
                }

                // Liveness: reap a slot whose heartbeat has frozen (client crashed without
                // detaching) so its zombie ring/meter doesn't linger and its slot frees up.
                const std::uint64_t hb = reg.slots[slot].heartbeat.load(std::memory_order_relaxed);
                if (hb != lastHeartbeat[slot])
                {
                    lastHeartbeat[slot] = hb;
                    staleFrames[slot]   = 0;
                }
                else
                {
                    staleFrames[slot] += (std::uint64_t) numFrames;
                    if (staleFrames[slot] > reapThresholdFrames)
                    {
                        reg.slots[slot].active.store(0, std::memory_order_release);   // reap (a stalled client sees its token gone and stops writing)
                        clientPeakLevel[slot].store(0.0f, std::memory_order_relaxed);
                        clientPeakLevelL[slot].store(0.0f, std::memory_order_relaxed);
                        clientPeakLevelR[slot].store(0.0f, std::memory_order_relaxed);
                        clientHold[slot].clear();
                        lastHeartbeat[slot] = 0;
                        staleFrames[slot]   = 0;
                        ++stats.reapedClients;
                        continue;                                                    // don't sum a dead client
                    }
                }
                ++stats.activeClients;

                AudioRingView ring = mem->ring(slot);
                if (! ring.hasGeometry(kMaxChannels, kRingCapacityFrames))
                    continue;   // a corrupted header would overrun the de-interleave scratch: skip this client
                // The channel count comes from shared memory any process can write: clamp it to what the scratch holds.
                const int rc  = juce::jlimit(1, kMaxChannels, ring.numChannels());
                float*    tmp = scratch.data();                       // interleaved, rc channels
                // Never read more than the de-interleave scratch was sized for in prepare()
                // — a driver delivering a block larger than the prepared max must not overrun.
                const int want = std::min(numFrames, maxBlockFrames);
                const int got  = ring.readFrames(tmp, want);          // ≤ want; short = underrun
                if (got < numFrames)
                    stats.underrunFrames += (numFrames - got);
                if (got < want)   // a block larger than the prepared maximum is clipped by us, not a client underrun
                    reg.slots[slot].underrunFrames.fetch_add((std::uint64_t) (want - got), std::memory_order_relaxed);   // per client, for the UI

                // Frames after a gap come back through the same short fade the gap began with.
                for (int i = 0; i < got && backFade[slot] > 0; ++i, --backFade[slot])
                {
                    const float g = 1.0f - (float) backFade[slot] / (float) dropFadeFrames;
                    for (int c = 0; c < rc; ++c) tmp[(std::size_t) i * (std::size_t) rc + (std::size_t) c] *= g;
                }

                // Mixer strip: mute / solo gate, then gain + linear stereo balance.
                const bool  muted   = clientMute[slot].load(std::memory_order_relaxed) != 0;
                const bool  soloed  = clientSolo[slot].load(std::memory_order_relaxed) != 0;
                const bool  audible = ! muted && (! anySolo || soloed);
                const float gain    = audible ? clientGain[slot].load(std::memory_order_relaxed) : 0.0f;
                const float pan     = clientPan[slot].load(std::memory_order_relaxed);
                const float gainL   = gain * (pan > 0.0f ? 1.0f - pan : 1.0f);
                const float gainR   = gain * (pan < 0.0f ? 1.0f + pan : 1.0f);
                // Fader, pan, mute and solo ramp across the block from where the last one ended.
                if (! stripPrimed[slot]) { stripNow[slot][0] = gainL; stripNow[slot][1] = gainR; stripPrimed[slot] = true; }
                const float from[2] = { stripNow[slot][0], stripNow[slot][1] };
                const float step[2] = { got > 0 ? (gainL - from[0]) / (float) got : 0.0f, got > 0 ? (gainR - from[1]) / (float) got : 0.0f };
                if (got > 0) { stripNow[slot][0] = gainL; stripNow[slot][1] = gainR; }

                // De-interleave the frames we got, apply the strip, and add into the master,
                // tracking this client's post-fader peak. A mono ring feeds every output
                // channel; otherwise map channel-for-channel (clamped). ch1 = R, else L.
                // Per-channel constants (source index + gain) are hoisted out of the sample
                // loop — the inner loop is then a tight multiply-add on the audio thread.
                float chPk[2] = { 0.0f, 0.0f };   // post-fader peak per output channel (L, R) for the stereo meter
                const bool eqOn = clientEqActive[slot].load(std::memory_order_relaxed) != 0;
                if (eqOn && ! clientEqWasOn[slot])
                    clientEqInsert[slot].reset();   // arming starts from clean filter state, not the last tenant's
                clientEqWasOn[slot] = eqOn;
                if (eqOn && got > 0)
                {
                    // Armed EQ: de-interleave the client's frames (mono ring feeds every
                    // channel), run the 3-band EQ in place, then sum the EQ'd output into
                    // the master with the strip gain/pan + post-fader peak.
                    for (int ch = 0; ch < chans; ++ch)
                    {
                        const int rch  = ch < rc ? ch : rc - 1;
                        float*    dst  = eqScratch.getWritePointer(ch);
                        for (int i = 0; i < got; ++i)
                            dst[i] = tmp[(std::size_t) i * (std::size_t) rc + (std::size_t) rch];
                    }
                    for (int b = 0; b < kEqBands; ++b)
                        eqVp.insertParam[b] = clientEqParam[slot][b].load(std::memory_order_relaxed);
                    float grDummy = 0.0f;
                    clientEqInsert[slot].process(eqScratch, got, chans, eqVp, grDummy);

                    for (int ch = 0; ch < chans; ++ch)
                    {
                        const float  g0 = from[ch == 1 ? 1 : 0], dg = step[ch == 1 ? 1 : 0];
                        const float* src   = eqScratch.getReadPointer(ch);
                        float* const outCh = output[ch];
                        for (int i = 0; i < got; ++i)
                        {
                            const float v = src[i] * (g0 + dg * (float) (i + 1));
                            outCh[i] += v;
                            if (ch < 2) chPk[ch] = std::max(chPk[ch], std::fabs(v));
                        }
                    }
                }
                else
                {
                    // Flat strip (default): the original interleaved sum — bit-exact, no EQ cost.
                    for (int ch = 0; ch < chans; ++ch)
                    {
                        const int   rch = ch < rc ? ch : rc - 1;
                        const float g0 = from[ch == 1 ? 1 : 0], dg = step[ch == 1 ? 1 : 0];
                        float* const outCh = output[ch];
                        for (int i = 0; i < got; ++i)
                        {
                            const float v = tmp[(std::size_t) i * (std::size_t) rc + (std::size_t) rch] * (g0 + dg * (float) (i + 1));
                            outCh[i] += v;
                            if (ch < 2) chPk[ch] = std::max(chPk[ch], std::fabs(v));
                        }
                    }
                }
                // A ring that runs short fades from its last sample instead of dropping to zero.
                if (got > 0)
                    for (int ch = 0; ch < std::min(chans, 2); ++ch)
                        lastOut[slot][ch] = (eqOn ? eqScratch.getReadPointer(ch)[got - 1]
                                                  : tmp[(std::size_t) (got - 1) * (std::size_t) rc + (std::size_t) std::min(ch, rc - 1)])
                                          * (from[ch] + step[ch] * (float) got);
                if (got < want)
                {
                    if (got > 0) addDropFade(slot, output, chans, 0, got);
                    if (got > 0 || lastOut[slot][0] != 0.0f || lastOut[slot][1] != 0.0f) startDropFade(slot);
                    addDropFade(slot, output, chans, got, numFrames);
                    backFade[slot] = dropFadeFrames;
                }
                else addDropFade(slot, output, chans, 0, numFrames);
                if (chans == 1) chPk[1] = chPk[0];   // a mono device: both bars show the one channel
                clientPeakLevel[slot] .store(std::max(chPk[0], chPk[1]), std::memory_order_relaxed);
                clientPeakLevelL[slot].store(chPk[0], std::memory_order_relaxed);
                clientPeakLevelR[slot].store(chPk[1], std::memory_order_relaxed);
                clientHold[slot].raise(chPk[0], chPk[1]);
            }
        }

        // Master-bus insert effects (two slots, like the products' master inserts). Each runs
        // in place on the summed bus when its algorithm isn't None (0). Wrapping `output`
        // (already-summed device buffers) in an AudioBuffer is alloc-free — it just refers.
        // The inserts were prepared for maxBlockFrames, so a larger driver block runs in prepared-size chunks.
        for (int w = 0; w < kMasterInserts; ++w)
        {
            const int algo = masterInsAlgo[w].load(std::memory_order_relaxed);
            if (maxBlockFrames <= 0) continue;   // not prepared yet: nothing to chunk by
            // An insert set to None runs on for a moment, so it crossfades to the dry sound instead of dropping out.
            if (algo > 0)                      masterInsertTail[w] = (int) (0.1 * sr);
            else if (masterInsertTail[w] > 0)  masterInsertTail[w] -= numFrames;
            else                               { masterInsert[w].beenDry(); continue; }
            masterVp.insertAlgo = algo;
            for (int s = 0; s < VoiceParams::kInsertSlotCount; ++s)
                masterVp.insertParam[s] = masterInsParam[w][s].load(std::memory_order_relaxed);
            for (int start = 0; start < numFrames; start += maxBlockFrames)
            {
                const int n = std::min(maxBlockFrames, numFrames - start);
                juce::AudioBuffer<float> chunk(output, chans, start, n);
                masterInsert[w].process(chunk, n, chans, masterVp);
            }
        }

        // Apply the master gain + safety soft-clip, then take the block peak for the meter.
        const float masterGain = masterGainLevel.load(std::memory_order_relaxed);
        if (masterGainNow < 0.0f) masterGainNow = masterGain;   // the first block starts where the fader is
        const float masterStep = (masterGain - masterGainNow) / (float) std::max(1, numFrames);
        float masterPkCh[2] = { 0.0f, 0.0f };   // per output channel (L, R) for the stereo meter
        for (int ch = 0; ch < chans; ++ch)
            for (int i = 0; i < numFrames; ++i)
            {
                const float v = masterSoftClip(output[ch][i] * (masterGainNow + masterStep * (float) (i + 1)));
                output[ch][i] = v;
                if (ch < 2) masterPkCh[ch] = std::max(masterPkCh[ch], std::fabs(v));
            }
        masterGainNow = masterGain;
        if (chans == 1) masterPkCh[1] = masterPkCh[0];
        masterPeakLevel .store(std::max(masterPkCh[0], masterPkCh[1]), std::memory_order_relaxed);
        masterPeakLevelL.store(masterPkCh[0], std::memory_order_relaxed);
        masterPeakLevelR.store(masterPkCh[1], std::memory_order_relaxed);
        masterHold.raise(masterPkCh[0], masterPkCh[1]);

        // Advance the master by this block and report how many MIDI-clock pulses it crossed, and
        // where: the beat runs linearly across the block, so pulse k lands at the first frame whose
        // beat reaches k / 24.

        const std::uint64_t before    = clock.pulsesElapsed(24);
        const double        startBeat = clock.beats();
        clock.advance(numFrames);
        stats.midiPulsesInBlock = clock.pulsesElapsed(24) - before;
        // The rate advance() actually used (exact even if the tempo was changed mid-callback).
        const double beatsPerFrame = numFrames > 0 ? (clock.beats() - startBeat) / numFrames : 0.0;
        for (std::uint64_t k = before + 1; k <= before + stats.midiPulsesInBlock; ++k)
        {
            const double frame = beatsPerFrame > 0.0 ? std::ceil(((double) k / 24.0 - startBeat) / beatsPerFrame) : 0.0;
            if (stats.numPulseOffsets == BlockStats::kMaxPulseOffsets) break;   // the rest go at the block end
            stats.pulseOffsets[stats.numPulseOffsets++] = (int) std::clamp(frame, 0.0, (double) (numFrames - 1));
        }
        return stats;
    }

private:
    TransportSnapshot snapshot(std::uint32_t numFrames) const noexcept
    {
        TransportSnapshot s;
        s.samplePos   = clock.samplePosition();
        s.ppqPosition = clock.beats();              // accumulated; tempo-change safe
        s.tempoBpm    = clock.tempo();
        s.sampleRate  = (std::uint32_t) sr;
        s.playing     = clock.isPlaying() ? 1u : 0u;
        s.blockSize   = numFrames;
        s.outputLatencyFrames = (std::uint32_t) juce::jmax(0, outputLatency.load(std::memory_order_relaxed));
        return s;
    }

    // Resets the external-clock servo and publishes a quiet lamp (audio thread).
    void clearServoState() noexcept
    {
        servoActive        = false;
        offsetPendingBeats = 0.0;
        servoDrifting      = false;
        errorAverage  = 0.0;
        phaseErrorBeats.store(0.0f, std::memory_order_relaxed);
        clockDrifting.store(0u, std::memory_order_relaxed);
    }

    MuLinkServerMemory* mem = nullptr;
    TransportClock      clock;
    double              sr = 48000.0;
    std::atomic<int>    outputLatency { 0 };   // device output latency, frames (see setOutputLatencyFrames)
    int                 maxBlockFrames = 0;   // de-interleave scratch capacity (frames)
    std::vector<float>  scratch;   // de-interleave buffer, allocated in prepare()

    std::atomic<int>           syncOffset      { 0 };      // UI → audio thread (external clock), ms
    std::atomic<float>         phaseErrorBeats { 0.0f };   // audio thread → UI: servo error (abs, beats)
    std::atomic<std::uint32_t> clockDrifting   { 0u };     // audio thread → UI: 1 = drifting
    bool                       servoDrifting   = false;    // audio thread only: the hysteresis state
    double                     errorAverage    = 0.0;      // audio thread only: averaged signed servo error (beats)
    bool                       servoActive     = false;    // audio thread only: the previous block was servoed
    double                     lastOffsetBeats = 0.0;      // audio thread only: the offset the previous servoed block aimed at
    double                     offsetPendingBeats = 0.0;   // audio thread only: offset change the slew has not closed yet (beats)

    std::atomic<ClockSource> clockSource { ClockSource::Internal };
    MidiClockEstimator*      midiClock = nullptr;   // not owned (lives in AudioServer)

    // External-MIDI stall watchdog (audio-thread only).
    std::uint64_t lastExtPulseCount       = 0;
    static constexpr double kPhaseServoSeconds = 0.5;   // external-clock phase servo time constant
    bool          preparedOnce            = false;   // a later prepare keeps the song position
    bool          wasPlaying              = false;   // audio thread: last block's play state (transport out)
    bool          rewoundInBlock          = false;   // audio thread: the clock was rewound this block
    std::atomic<bool> rewindRequest       { false }; // UI → audio thread
    std::atomic<bool> playRequest         { false }; // UI → audio thread (internal clock)
    std::atomic<double> tempoRequest      { 120.0 }; // UI → audio thread (internal clock)
    std::uint64_t extStaleFrames          = 0;
    std::uint64_t extStaleThresholdFrames = 0;
    std::atomic<float>  clientPeakLevel[kMaxClients];   // latest per-block peak, per slot
    std::atomic<float>  masterPeakLevel { 0.0f };       // latest per-block summed peak
    std::atomic<float>  clientPeakLevelL[kMaxClients];  // the same, left channel only
    std::atomic<float>  clientPeakLevelR[kMaxClients];  // and right
    std::atomic<float>  masterPeakLevelL { 0.0f };
    std::atomic<float>  masterPeakLevelR { 0.0f };
    mu_audio::MeterHold clientHold[kMaxClients];        // the largest peak since the meter last looked, per slot
    mu_audio::MeterHold masterHold;

    // Liveness tracking (audio-thread only). A frozen heartbeat for reapThresholdFrames
    // means the client died without detaching → reap its slot.
    std::uint64_t lastHeartbeat[kMaxClients] {};
    std::uint64_t staleFrames[kMaxClients] {};
    std::uint64_t reapThresholdFrames = 0;

    // Per-client mixer strip + master (message thread writes, audio thread reads).
    std::atomic<float>         clientGain[kMaxClients];
    std::atomic<float>         clientPan[kMaxClients];
    std::atomic<std::uint32_t> clientMute[kMaxClients];
    std::atomic<std::uint32_t> clientSolo[kMaxClients];
    std::atomic<float>         masterGainLevel { 1.0f };

    // Per-client 3-band EQ insert (message thread writes params, audio thread reads/runs).
    std::atomic<float>         clientEqParam[kMaxClients][kEqBands];   // normalised, 0.5 = flat
    std::atomic<std::uint32_t> clientEqActive[kMaxClients];           // 0 = flat (skip), 1 = armed
    EqInsert                   clientEqInsert[kMaxClients];           // audio-thread DSP state
    bool                       clientEqWasOn[kMaxClients] {};         // audio thread only: last block's EQ state
    VoiceParams                eqVp;                                  // shared param carrier (algo 6)
    juce::AudioBuffer<float>   eqScratch;                             // de-interleave buffer (EQ path)

    // Two master-bus inserts (message thread writes params, audio thread reads/runs).
    std::atomic<int>           masterInsAlgo[kMasterInserts] { };                       // 0 = None
    std::atomic<float>         masterInsParam[kMasterInserts][VoiceParams::kInsertSlotCount] { };
    // Audio thread only: a client that runs short or leaves fades from its last sample to zero, and fades in when it returns.
    int                        dropFadeFrames = 128;                  // 2.7 ms at any sample rate (prepare)
    float                      lastOut[kMaxClients][2] {};            // its last sample sent to the mix (L, R)
    float                      dropFrom[kMaxClients][2] {};           // where the running fade started
    int                        dropLeft[kMaxClients] {};              // frames of it left
    int                        backFade[kMaxClients] {};              // frames of the fade-in left
    void startDropFade(int slot) noexcept
    {
        const float left = (float) dropLeft[slot] / (float) dropFadeFrames;   // what an unfinished fade still adds
        for (int c = 0; c < 2; ++c) { dropFrom[slot][c] = dropFrom[slot][c] * left + lastOut[slot][c]; lastOut[slot][c] = 0.0f; }
        dropLeft[slot] = dropFadeFrames;
    }
    void addDropFade(int slot, float* const* output, int chans, int begin, int end) noexcept
    {
        for (int i = begin; i < end && dropLeft[slot] > 0; ++i)
        {
            const float g = (float) --dropLeft[slot] / (float) dropFadeFrames;
            for (int c = 0; c < chans; ++c) output[c][i] += dropFrom[slot][c == 1 ? 1 : 0] * g;
        }
    }

    float                      stripNow[kMaxClients][2] {};           // audio thread only: the strip gains (L, R) the last block ended at
    bool                       stripPrimed[kMaxClients] {};
    float                      masterGainNow = -1.0f;                 // audio thread only; negative = no block yet
    int                        masterInsertTail[kMasterInserts] {};   // audio thread only: frames left to run an insert set to None
    InsertProcessor            masterInsert[kMasterInserts];          // audio-thread DSP state
    VoiceParams                masterVp;                              // shared param carrier
};

} // namespace mu_link
