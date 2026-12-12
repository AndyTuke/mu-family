#pragma once

#include <atomic>
#include <cstdint>

#include "ServerEngine.h"
#include "../Ipc/MuLinkServerMemory.h"
#include "../Clock/MidiClockOut.h"
#include "../Clock/MidiClockInput.h"

#include <juce_audio_devices/juce_audio_devices.h>

// AudioServer — owns the one hardware output device and runs the single audio callback
// that drives the whole mu-link bus. It is a thin shell: each callback it hands the
// device's output buffer to ServerEngine (publish transport → sum client rings → advance
// clock) and queues this block's MIDI-clock pulses at their frame offsets. All the sacred, lock-free real-time
// work lives in ServerEngine; this class only manages device lifetime + wiring.
//
// Backend is runtime-selectable through the standard JUCE AudioDeviceManager (WASAPI
// shared/exclusive, DirectSound, or ASIO when the SDK is present) — exposed via
// audioDeviceManager() so the GUI (L3) can host a device picker.
namespace mu_link
{

class AudioServer : private juce::AudioIODeviceCallback
{
public:
    AudioServer()
    {
        engine.attachMemory(&mem);
        engine.attachMidiClock(&midiClockInput.estimator());   // available when in ExternalMidi mode
    }
    ~AudioServer() override { stop(); }

    AudioServer(const AudioServer&)            = delete;
    AudioServer& operator=(const AudioServer&) = delete;

    // Create the shared-memory bus and open the default output device (0 in / 2 out).
    // Returns false only if the bus can't be created; a device that fails to open is
    // non-fatal — the callback is registered regardless, so a device chosen later via
    // the GUI's picker starts driving the bus with no restart.
    bool start(double preferredTempo = 120.0)
    {
        if (started)
            return true;
        if (! mem.create())
            return false;

        busCreated  = true;
        engineTempo = preferredTempo;
        deviceManager.initialiseWithDefaultDevices(0, 2);   // selector can repair/change later
        deviceManager.addAudioCallback(this);
        deviceManager.addMidiInputDeviceCallback({}, &midiClockInput);   // all enabled MIDI ins → clock estimator
        started = true;
        return true;
    }

    void stop()
    {
        if (! started)
            return;
        deviceManager.removeMidiInputDeviceCallback({}, &midiClockInput);
        deviceManager.removeAudioCallback(this);
        deviceManager.closeAudioDevice();
        started = false;
    }

    bool isRunning() const noexcept { return started; }

    // Headless operation (tests and tools): create the bus and prepare the engine without opening a
    // device, then render blocks by hand exactly as the device callback would. Not for use with start().
    bool startHeadless(double sampleRate, int blockSize, double tempo = 120.0)
    {
        if (busCreated || ! mem.create())
            return false;
        busCreated  = true;
        engineTempo = tempo;
        deviceSampleRate = sampleRate;
        engine.prepare(sampleRate, blockSize, tempo);
        return true;
    }
    BlockStats renderBlockHeadless(float* const* output, int numChannels, int numFrames) noexcept
    {
        return engine.renderBlock(output, numChannels, numFrames);
    }

    // True once the shared-memory bus exists, so the transport it publishes can be read.
    bool hasBus() const noexcept { return busCreated; }

    // Device picker / metering host for the GUI (L3).
    juce::AudioDeviceManager& audioDeviceManager() noexcept { return deviceManager; }
    const ServerEngine&       serverEngine() const noexcept { return engine; }
    MuLinkServerMemory&       sharedMemory() noexcept       { return mem; }
    ClientRegistry&           registry() noexcept           { return mem.registry(); }

    // Live levels for the GUI meters (linear peak, 0–1).
    float clientPeak(int slot) const noexcept { return engine.clientPeak(slot); }
    float masterPeak()         const noexcept { return engine.masterPeak(); }
    const std::atomic<float>& clientPeakMeter(int slot) const noexcept { return engine.clientPeakMeter(slot); }
    const std::atomic<float>& masterPeakMeter() const noexcept { return engine.masterPeakMeter(); }
    const std::atomic<float>& clientPeakMeterL(int slot) const noexcept { return engine.clientPeakMeterL(slot); }
    const std::atomic<float>& clientPeakMeterR(int slot) const noexcept { return engine.clientPeakMeterR(slot); }
    const std::atomic<float>& masterPeakMeterL() const noexcept { return engine.masterPeakMeterL(); }
    const std::atomic<float>& masterPeakMeterR() const noexcept { return engine.masterPeakMeterR(); }
    mu_audio::MeterHold& clientMeterHold(int slot) noexcept { return engine.clientMeterHold(slot); }
    mu_audio::MeterHold& masterMeterHold() noexcept { return engine.masterMeterHold(); }

    // Per-client mixer strip + master, driven by the GUI.
    void setClientGain(int slot, float g) noexcept { engine.setClientGain(slot, g); }
    void setClientPan (int slot, float p) noexcept { engine.setClientPan(slot, p); }
    void setClientMute(int slot, bool m)  noexcept { engine.setClientMute(slot, m); }
    void setClientSolo(int slot, bool s)  noexcept { engine.setClientSolo(slot, s); }
    void setClientEqParam(int slot, int band, float v) noexcept { engine.setClientEqParam(slot, band, v); }
    float clientEqValue(int slot, int band) const noexcept { return engine.clientEqValue(slot, band); }
    void setMasterInsertAlgo(int which, int algo)   noexcept { engine.setMasterInsertAlgo(which, algo); }
    void setMasterInsertParam(int which, int slot, float v) noexcept { engine.setMasterInsertParam(which, slot, v); }
    int   masterInsertAlgo(int which)  const noexcept { return engine.masterInsertAlgo(which); }
    float masterInsertParam(int which, int slot) const noexcept { return engine.masterInsertParam(which, slot); }
    void setMasterGain(float g)           noexcept { engine.setMasterGain(g); }
    float clientGainValue(int slot) const noexcept { return engine.clientGainValue(slot); }
    bool  clientMuted    (int slot) const noexcept { return engine.clientMuted(slot); }
    double sampleRate() const noexcept { return deviceSampleRate; }   // the device's current rate (UI: Latency in ms)
    bool  clientSoloed   (int slot) const noexcept { return engine.clientSoloed(slot); }
    float masterGainValue()         const noexcept { return engine.masterGainValue(); }

    // Render-ahead depth the clients are asked for (0 = each client's own default), and the per-client dropout count.
    void requestClientDepth(int slot, int frames) noexcept { engine.requestClientDepth(slot, frames); }
    std::uint64_t clientUnderrunFrames(int slot) const noexcept { return engine.clientUnderrunFrames(slot); }

    void setTempo(double bpm) noexcept           { engineTempo = bpm; engine.setTempo(bpm); }   // kept for a re-prepare
    void setPlaying(bool shouldPlay) noexcept    { engine.setPlaying(shouldPlay); }
    void rewind() noexcept                       { engine.rewind(); }   // back to the top at the next block

    // Sync offset (ms the app plays earlier than the external clock says, to cancel output latency).
    // The engine's external-clock phase servo applies it.
    void setSyncOffsetMs(int ms) noexcept        { engine.setSyncOffsetMs(ms); }
    int  syncOffsetMs()    const noexcept        { return engine.syncOffsetMs(); }

    // Clock source (L7): Internal (master) or ExternalMidi (slave to incoming MIDI clock).
    void        setClockSource(ClockSource s) noexcept { engine.setClockSource(s); }
    ClockSource clockSourceMode()       const noexcept { return engine.clockSourceMode(); }
    double      externalBpm()           const noexcept { return midiClockInput.estimator().bpm(); }
    bool        externalRunning()       const noexcept { return midiClockInput.estimator().isRunning(); }
    std::uint64_t externalPulseCount()  const noexcept { return midiClockInput.estimator().pulseCount(); }
    // The phase servo's remaining error (beats, absolute) and its Drifting verdict, for the clock lamp.
    float externalPhaseErrorBeats() const noexcept { return engine.externalPhaseErrorBeats(); }
    bool  externalDrifting()        const noexcept { return engine.externalDrifting(); }
    // The estimator the MIDI input feeds; a test feeds it pulses directly.
    MidiClockEstimator& midiClockEstimator() noexcept { return midiClockInput.estimator(); }

private:
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override
    {
        deviceSampleRate = device->getCurrentSampleRate();
        engine.prepare(deviceSampleRate,
                       device->getCurrentBufferSizeSamples(),
                       engineTempo);
        // MIDI clock out follows the picker's default output. The device manager only swaps that
        // port between audioDeviceStopped() and here, so this is the safe point to pick it up.
        midiClock.setOutput(deviceManager.getDefaultMidiOutput());
        outputLatencyFrames = device->getOutputLatencyInSamples();
        engine.setOutputLatencyFrames(outputLatencyFrames);   // clients time MIDI to land with the audio
        // Opening (or re-opening) a device must not dictate transport state — the
        // app starts stopped and a device change mid-session preserves play/stop.
    }

    void audioDeviceStopped() override { midiClock.setOutput(nullptr); }   // the port may be closed next

    void audioDeviceIOCallbackWithContext(const float* const* /*inputs*/, int /*numInputs*/,
                                          float* const* outputChannelData, int numOutputChannels,
                                          int numSamples,
                                          const juce::AudioIODeviceCallbackContext& /*context*/) override
    {
        // Stamp the block at callback entry so render time doesn't move the clock pulses.
        const double blockStartMs = juce::Time::getMillisecondCounterHiRes();
        const BlockStats stats = engine.renderBlock(outputChannelData, numOutputChannels, numSamples);
        midiClock.emit(blockStartMs, stats.transportBytes, stats.numTransportBytes,
                       stats.pulseOffsets, stats.numPulseOffsets,
                       (int) stats.midiPulsesInBlock, numSamples, deviceSampleRate, outputLatencyFrames);
    }

    juce::AudioDeviceManager deviceManager;
    MuLinkServerMemory       mem;
    ServerEngine             engine;
    MidiClockOut             midiClock;
    MidiClockInput           midiClockInput;
    double                   engineTempo = 120.0;
    double                   deviceSampleRate = 48000.0;
    int                      outputLatencyFrames = 0;   // device output latency, set before the callbacks start
    bool                     started     = false;
    bool                     busCreated  = false;
};

} // namespace mu_link
