// Tests for the Stage L2 ServerEngine - the headless real-time core: transport publish
// (read back through the seqlock snapshot), lock-free summing of client rings, underrun
// zero-fill, and the 24-ppqn MIDI-clock pulse math. The device-owning AudioServer is a
// thin shell over this and is exercised by the runnable mu-link-server app, not here.

#include <juce_core/juce_core.h>
#include <memory>
#include <vector>
#include "../Server/ServerEngine.h"
#include "../Ipc/MuLinkServerMemory.h"
#include "../Clock/MidiClockEstimator.h"
#include "../Clock/ClockLock.h"
#include "../Clock/MidiClockOut.h"
#include "../Clock/MidiClockInput.h"
#include "Link/MuLinkSharedMemory.h"
#include "Tests/ClickMeter.h"        // mu-core
#include "Plugin/MidiClockSync.h"   // mu-core: the receiver the round-trip test feeds

#ifdef _WIN32

using namespace mu_link;

namespace
{
    // Build a float*[] over per-channel buffers for renderBlock.
    struct OutputBuffers
    {
        explicit OutputBuffers(int numChannels, int numFrames)
            : storage((std::size_t) numChannels, std::vector<float>((std::size_t) numFrames, -99.0f))
        {
            for (auto& ch : storage) ptrs.push_back(ch.data());
        }
        float* const* data() { return ptrs.data(); }
        std::vector<std::vector<float>> storage;
        std::vector<float*>             ptrs;
    };

    // Write `numFrames` stereo frames into a client's producer ring; value = gen(i, ch).
    template <typename Fn>
    void produce(MuLinkClientMemory& client, int numFrames, Fn gen)
    {
        std::vector<float> in((std::size_t) numFrames * (std::size_t) kMaxChannels);
        for (int i = 0; i < numFrames; ++i)
            for (int c = 0; c < kMaxChannels; ++c)
                in[(std::size_t) i * kMaxChannels + c] = gen(i, c);
        client.ring().writeFrames(in.data(), numFrames);
    }
}

class ServerEngineTest : public juce::UnitTest
{
public:
    ServerEngineTest() : juce::UnitTest("mu-link Server / ServerEngine") {}

    void runTest() override
    {
        beginTest("publishes a start-of-block transport readable through the seqlock");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 256, 120.0);
            engine.setPlaying(true);

            OutputBuffers out(2, 256);
            engine.renderBlock(out.data(), 2, 256);

            auto s = readTransport(mem.transport());
            expectEquals((int) s.samplePos, 0);          // start-of-block position of block 1
            expectEquals((int) s.blockSize, 256);
            expectEquals((int) s.sampleRate, 48000);
            expectEquals((int) s.playing, 1);
            expect(s.tempoBpm == 120.0, "tempo not published");

            engine.renderBlock(out.data(), 2, 256);
            s = readTransport(mem.transport());
            expectEquals((int) s.samplePos, 256);        // advanced by one block
        }

        beginTest("a stopped transport holds position and emits no pulses");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 24000, 120.0);
            engine.setPlaying(false);

            OutputBuffers out(2, 24000);
            auto st = engine.renderBlock(out.data(), 2, 24000);
            expectEquals((int) st.midiPulsesInBlock, 0);
            expectEquals((int) readTransport(mem.transport()).samplePos, 0);
        }

        beginTest("sums two client rings sample-accurately into the master");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 64, 120.0);
            engine.setPlaying(true);

            MuLinkClientMemory a, b;
            expect(a.open() && b.open(), "clients failed to attach");
            expectEquals(a.claimSlot("a", 2), 0);
            expectEquals(b.claimSlot("b", 2), 1);

            // Sub-knee levels so the master soft-clip is transparent and the sum is exact.
            produce(a, 64, [](int i, int c) { return 0.001f * (float) (i * 2 + c); });
            produce(b, 64, [](int i, int c) { return 0.4f + 0.001f * (float) (i * 2 + c); });

            OutputBuffers out(2, 64);
            auto st = engine.renderBlock(out.data(), 2, 64);
            expectEquals(st.activeClients, 2);
            expectEquals(st.underrunFrames, 0);

            bool ok = true;
            for (int i = 0; i < 64; ++i)
                for (int c = 0; c < 2; ++c)
                {
                    const float expected = 0.4f + 0.002f * (float) (i * 2 + c);   // A + B
                    if (std::abs(out.storage[(std::size_t) c][(std::size_t) i] - expected) > 1.0e-5f) ok = false;
                }
            expect(ok, "summed master does not match A+B");
        }

        beginTest("the meters publish left and right peaks per client and for the master; the combined peak is the larger");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 64, 120.0);
            engine.setPlaying(true);

            MuLinkClientMemory a;
            expect(a.open(), "client failed to attach");
            expectEquals(a.claimSlot("a", 2), 0);

            // Left carries 0.30, right 0.10 (sub-knee, so the master soft-clip leaves them alone).
            produce(a, 64, [](int, int c) { return c == 0 ? 0.30f : 0.10f; });
            OutputBuffers out(2, 64);
            engine.renderBlock(out.data(), 2, 64);

            expectWithinAbsoluteError(engine.clientPeakMeterL(0).load(), 0.30f, 1.0e-4f);
            expectWithinAbsoluteError(engine.clientPeakMeterR(0).load(), 0.10f, 1.0e-4f);
            expectWithinAbsoluteError(engine.clientPeak(0), 0.30f, 1.0e-4f);   // the combined peak is the larger
            expectWithinAbsoluteError(engine.masterPeakMeterL().load(), 0.30f, 1.0e-3f);
            expectWithinAbsoluteError(engine.masterPeakMeterR().load(), 0.10f, 1.0e-3f);
            expectWithinAbsoluteError(engine.masterPeak(), engine.masterPeakMeterL().load(), 1.0e-6f);

            // A mono output device: both bars show the one channel.
            produce(a, 64, [](int, int) { return 0.20f; });
            OutputBuffers mono(1, 64);
            engine.renderBlock(mono.data(), 1, 64);
            expectWithinAbsoluteError(engine.clientPeakMeterR(0).load(), engine.clientPeakMeterL(0).load(), 1.0e-6f);
            expectWithinAbsoluteError(engine.masterPeakMeterR().load(), engine.masterPeakMeterL().load(), 1.0e-6f);
            expect(engine.clientPeakMeterL(0).load() > 0.1f, "the mono output still meters the client");
        }

        beginTest("an underrun fades from the last frame to silence and is counted");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 64, 120.0);
            engine.setPlaying(true);

            MuLinkClientMemory a;
            expect(a.open(), "client failed to attach");
            expectEquals(a.claimSlot("short", 2), 0);
            produce(a, 10, [](int, int) { return 0.5f; });   // only 10 of 64 frames (sub-knee level)

            OutputBuffers out(2, 64);
            auto st = engine.renderBlock(out.data(), 2, 64);
            expectEquals(st.underrunFrames, (64 - 10));

            bool headOk = true, tailFades = true;
            for (int i = 0; i < 64; ++i)
                for (int c = 0; c < 2; ++c)
                {
                    const float v = out.storage[(std::size_t) c][(std::size_t) i];
                    if (i < 10) { if (std::abs(v - 0.5f) > 1.0e-6f) headOk = false; }
                    else        { const float d = out.storage[(std::size_t) c][(std::size_t) (i - 1)] - v; if (d <= 0.0f || d > 0.01f) tailFades = false; }
                }
            expect(headOk, "available frames not summed");
            expect(tailFades, "the missing frames do not fade - a step would click the master");

            // The shortfall is also counted per client, for the UI, and reset when a slot is claimed.
            expectEquals((int) engine.clientUnderrunFrames(0), 64 - 10);
            expectEquals((int) mem.registry().slots[0].underrunFrames.load(), 64 - 10);
            engine.renderBlock(out.data(), 2, 64);
            expectEquals((int) engine.clientUnderrunFrames(0), (64 - 10) + 64);   // cumulative: the ring is now empty, so a whole block is short
            for (int b = 0; b < 2; ++b) engine.renderBlock(out.data(), 2, 64);
            expectEquals(out.storage[0][63], 0.0f, "and the fade ends in silence");
            a.releaseSlot();
            MuLinkClientMemory again;
            expect(again.open(), "client failed to re-attach");
            expectEquals(again.claimSlot("fresh", 2), 0);
            expectEquals((int) engine.clientUnderrunFrames(0), 0);                // a new client starts clean
        }

        beginTest("a freed slot's unread audio is drained, so the next client to attach starts on an empty ring");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 64, 120.0);
            engine.setPlaying(true);

            MuLinkClientMemory a;
            expect(a.open(), "client failed to attach");
            expectEquals(a.claimSlot("leaves-early", 2), 0);
            produce(a, 500, [](int, int) { return 0.5f; });
            a.releaseSlot();                                  // leaves with 500 frames unread

            OutputBuffers out(2, 64);
            engine.renderBlock(out.data(), 2, 64);            // the server sees the free slot and drains it
            expectEquals(mem.ring(0).readAvailable(), 0);

            MuLinkClientMemory b;
            expect(b.open(), "client failed to attach");
            expectEquals(b.claimSlot("next", 2), 0);          // the slot is claimable again, with nothing stale in it
            expectEquals(b.ring().readAvailable(), 0);
        }

        beginTest("the output latency is published in the transport; a depth request reaches the client slot");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 64, 120.0);
            engine.setOutputLatencyFrames(480);
            MuLinkClientMemory a;
            expect(a.open(), "client failed to attach");
            expectEquals(a.claimSlot("lat", 2), 0);

            OutputBuffers out(2, 64);
            engine.renderBlock(out.data(), 2, 64);
            expectEquals((int) readTransport(a.transport()).outputLatencyFrames, 480);

            engine.setOutputLatencyFrames(-5);   // nonsense never goes out negative
            engine.renderBlock(out.data(), 2, 64);
            expectEquals((int) readTransport(a.transport()).outputLatencyFrames, 0);

            engine.requestClientDepth(0, 2048);
            expectEquals((int) a.registry().slots[0].requestedDepthFrames.load(), 2048);
            engine.requestClientDepth(0, -3);    // clamped to "no request"
            expectEquals((int) a.registry().slots[0].requestedDepthFrames.load(), 0);
            engine.requestClientDepth(99, 4096); // an out-of-range slot is ignored
        }

        beginTest("MIDI-clock pulses track the clock at 24 ppqn");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 24000, 120.0);
            engine.setPlaying(true);

            OutputBuffers out(2, 24000);
            // 0.5 s at 120 BPM = 1 beat = 24 pulses.
            auto st = engine.renderBlock(out.data(), 2, 24000);
            expectEquals((int) st.midiPulsesInBlock, 24);
            // Next identical block crosses the next 24 pulses.
            st = engine.renderBlock(out.data(), 2, 24000);
            expectEquals((int) st.midiPulsesInBlock, 24);
        }

        beginTest("MIDI-clock pulses carry evenly spaced frame offsets across blocks");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 2048, 120.0);
            engine.setPlaying(true);

            // 120 BPM at 48 kHz = one pulse every 1000 frames; 2048-frame blocks put pulses at
            // different offsets in each block and leave some blocks with only two.
            OutputBuffers out(2, 2048);
            std::vector<juce::int64> at;
            for (int b = 0; b < 40; ++b)
            {
                const auto st = engine.renderBlock(out.data(), 2, 2048);
                expectEquals(st.numPulseOffsets, (int) st.midiPulsesInBlock, "every pulse has an offset");
                for (int i = 0; i < st.numPulseOffsets; ++i)
                    at.push_back((juce::int64) b * 2048 + st.pulseOffsets[i]);
            }
            expect(at.size() >= 80, "pulses crossed");
            int uneven = 0;
            for (size_t i = 1; i < at.size(); ++i)
                if (std::abs((at[i] - at[i - 1]) - 1000) > 1) ++uneven;
            expectEquals(uneven, 0, "pulse spacing off the 1000-frame grid");
            expect(std::abs(at.front() - 1000) <= 1, "first pulse one pulse period after start");
        }

        beginTest("MIDI clock in stamps pulses with the message timestamp, not the arrival time");
        {
            // Fake time: 120 BPM pulses 1/48 s apart carry exact capture timestamps while they all
            // arrive back to back, so only the carried stamp can give the right tempo.
            MidiClockInput in;
            for (int i = 0; i < 100; ++i)
            {
                auto m = juce::MidiMessage::midiClock();
                m.setTimeStamp(10.0 + i / 48.0);
                in.handleIncomingMidiMessage(nullptr, m);
            }
            expectWithinAbsoluteError(in.estimator().bpm(), 120.0, 1.0e-6);
            expectEquals((int) in.estimator().pulseCount(), 100);

            auto stamped = juce::MidiMessage::midiClock();
            stamped.setTimeStamp(3.25);
            expectWithinAbsoluteError(MidiClockInput::pulseTimestamp(stamped, 99.0), 3.25, 1.0e-12);
            expectWithinAbsoluteError(MidiClockInput::pulseTimestamp(juce::MidiMessage::midiClock(), 99.0), 99.0, 1.0e-12);
        }

        beginTest("MIDI due times include the published output latency");
        {
            expectWithinAbsoluteError(mu_core::midiDueStartMs(1000.0, 0, 0, 48000.0), 1000.0, 1.0e-9);
            expectWithinAbsoluteError(mu_core::midiDueStartMs(1000.0, 4800, 2400, 48000.0), 1000.0 + 100.0 + 50.0, 1.0e-9);
            expectWithinAbsoluteError(mu_core::midiDueStartMs(1000.0, 0, -5, 48000.0), 1000.0, 1.0e-9);   // negative = unknown
            expectWithinAbsoluteError(mu_core::midiDueStartMs(1000.0, 100, 100, 0.0), 1000.0, 1.0e-9);

            MidiClockOut clockOut(false);
            clockOut.armForTest();
            const int offsets[] = { 0, 480 };
            clockOut.emit(100.0, nullptr, 0, offsets, 2, 2, 1024, 48000.0, 2400);   // 50 ms of latency
            std::vector<double> sentAt;
            auto sink = [&](const juce::MidiMessage&, double due) { sentAt.push_back(due); };
            clockOut.sendDue(149.0, sink);
            expect(sentAt.empty(), "held back by the latency");
            clockOut.sendDue(1.0e12, sink);
            expectEquals((int) sentAt.size(), 2);
            if (sentAt.size() == 2)
            {
                expectWithinAbsoluteError(sentAt[0], 150.0, 1.0e-6);
                expectWithinAbsoluteError(sentAt[1], 160.0, 1.0e-6);
            }
        }

        beginTest("MIDI clock out sends each pulse when it is due, in order");
        {
            MidiClockOut clockOut(false);   // no sender thread: the test is the only reader
            std::vector<double> sentAt;
            auto sink = [&](const juce::MidiMessage& m, double due) { expect(m.isMidiClock()); sentAt.push_back(due); };
            const int offsets[] = { 0, 480, 960 };

            clockOut.emit(100.0, nullptr, 0, offsets, 3, 3, 1024, 48000.0);
            clockOut.sendDue(1.0e12, sink);
            expect(sentAt.empty(), "nothing is queued while no port is set");

            clockOut.armForTest();
            clockOut.emit(100.0, nullptr, 0, offsets, 3, 4, 1024, 48000.0);   // 4 pulses, only 3 offsets stored
            clockOut.sendDue(99.0, sink);
            expect(sentAt.empty(), "nothing is due before the block starts");
            clockOut.sendDue(110.0, sink);
            expectEquals((int) sentAt.size(), 2, "only the pulses due by 10 ms are sent");
            clockOut.sendDue(1.0e12, sink);
            expectEquals((int) sentAt.size(), 4);
            if (sentAt.size() == 4)
            {
                expectWithinAbsoluteError(sentAt[1] - sentAt[0], 10.0, 1.0e-6);
                expectWithinAbsoluteError(sentAt[2] - sentAt[1], 10.0, 1.0e-6);
                expectWithinAbsoluteError(sentAt[3], 100.0 + 1023 * 1000.0 / 48000.0, 1.0e-6, "overflow pulse at the block's last frame");
            }
        }

        beginTest("MIDI clock out queue fills to capacity and drains in order, then the sender is destroyed cleanly");
        {
            // Many pushes then destruction: guards the sender's layout (a stale object file once
            // made the queue overwrite the thread base and crash in the destructor).
            auto clockOut = std::make_unique<MidiClockOut>(false);
            clockOut->armForTest();
            const int offsets[] = { 0 };
            for (int i = 0; i < 600; ++i)
                clockOut->emit(1000.0 + i * 10.0, nullptr, 0, offsets, 1, 2, 64, 48000.0);   // 1200 pushes, the queue holds 1023

            int sent = 0;
            double last = -1.0;
            bool ordered = true;
            clockOut->sendDue(1.0e12, [&](const juce::MidiMessage&, double due) { ordered = ordered && due >= last; last = due; ++sent; });
            expectEquals(sent, 1023, "a full queue drops the overflow and keeps the rest");
            expect(ordered, "pulses leave in the order they were queued");
            clockOut.reset();   // must not crash
        }

        beginTest("MIDI transport out: Start + beat-0 pulse, Stop, Song Position + Continue, rewind");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 6000, 120.0);   // 6000 frames = 0.25 beat at 120 BPM
            OutputBuffers out(2, 6000);
            auto bytes = [](const BlockStats& st) { return std::vector<int>(st.transportBytes, st.transportBytes + st.numTransportBytes); };

            auto st = engine.renderBlock(out.data(), 2, 6000);
            expect(bytes(st).empty(), "stopped: nothing sent");

            engine.setPlaying(true);
            st = engine.renderBlock(out.data(), 2, 6000);
            expect(bytes(st) == std::vector<int>({ 0xFA, 0xF8 }), "play from the top: Start then the beat-0 pulse");
            for (int b = 0; b < 8; ++b) engine.renderBlock(out.data(), 2, 6000);   // now at beat 2.25

            engine.setPlaying(false);
            st = engine.renderBlock(out.data(), 2, 6000);
            expect(bytes(st) == std::vector<int>({ 0xFC }), "Stop");

            engine.setPlaying(true);
            st = engine.renderBlock(out.data(), 2, 6000);
            expect(bytes(st) == std::vector<int>({ 0xF2, 9, 0, 0xFB, 0xF8 }), "resume at beat 2.25: SPP 9 sixteenths, Continue, that pulse");

            engine.rewind();
            st = engine.renderBlock(out.data(), 2, 6000);
            expect(bytes(st) == std::vector<int>({ 0xFA, 0xF8 }), "a rewind while playing restarts the slaves");
        }

        beginTest("MIDI transport out: a resume off the sixteenth grid restarts everyone on the sixteenth");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 5520, 120.0);   // 5520 frames = 0.23 beat at 120 BPM
            OutputBuffers out(2, 5520);
            engine.setPlaying(true);
            for (int b = 0; b < 10; ++b) engine.renderBlock(out.data(), 2, 5520);   // beat 2.30
            engine.setPlaying(false);
            engine.renderBlock(out.data(), 2, 5520);
            engine.setPlaying(true);
            const auto st = engine.renderBlock(out.data(), 2, 5520);
            const std::vector<int> b(st.transportBytes, st.transportBytes + st.numTransportBytes);
            expect(b == std::vector<int>({ 0xF2, 9, 0, 0xFB, 0xF8 }), "SPP 9 (beat 2.25), Continue, pulse 54");
            expectWithinAbsoluteError(readTransport(mem.transport()).ppqPosition, 2.25, 1.0e-9,
                                      "clients restart on the same sixteenth as the slaves");
            expect(st.numPulseOffsets > 0 && std::abs(st.pulseOffsets[0] - 1000) <= 1, "next pulse (55) one pulse period later");
        }

        beginTest("external MIDI clock: the phase servo holds the grid on the master despite a tempo-estimate bias");
        {
            constexpr int kBlockFrames = 512;
            constexpr double kRate = 48000.0;
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            MidiClockEstimator est;
            engine.attachMidiClock(&est);
            engine.setClockSource(ClockSource::ExternalMidi);
            engine.prepare(kRate, kBlockFrames, 120.0);
            OutputBuffers out(2, kBlockFrames);

            // A 120 BPM master (a clock every 20.83 ms, the first, at t = 0, being tick 0). The
            // estimator is fed timestamps compressed by 0.1 % with +/- 0.5 ms of jitter, so its
            // tempo reads about 0.1 % fast: integrating that alone drifts 0.002 beat a second.
            const double pulsePeriod = 60.0 / (120.0 * 24.0);
            est.onStart();
            long n = 0;
            double worstSettled = 0.0, worst = 0.0;
            const int numBlocks = (int) (120.0 * kRate / kBlockFrames);   // two minutes
            for (int b = 0; b < numBlocks; ++b)
            {
                const double blockStart = (double) b * kBlockFrames / kRate;
                for (; (double) n * pulsePeriod <= blockStart; ++n)
                {
                    const double jitter = (((n * 7919) % 101) - 50) * 1.0e-5;          // +/- 0.5 ms
                    est.onClockPulse((double) n * pulsePeriod * 0.999 + jitter);
                }
                engine.renderBlock(out.data(), 2, kBlockFrames);
                const double err = std::abs(readTransport(mem.transport()).ppqPosition - blockStart * 2.0);
                if (b > 0) worst = juce::jmax(worst, err);
                if (blockStart > 10.0) worstSettled = juce::jmax(worstSettled, err);
            }
            logMessage("  phase servo: worst error " + juce::String(worst, 5) + " beat, settled " + juce::String(worstSettled, 5));
            expectLessOrEqual(worstSettled, 0.01, "the grid stays on the master (unservoed it would be 0.24 beat out)");
        }

        beginTest("TimedMidiOut: a block is stamped by sample position; long messages are dropped");
        {
            mu_core::TimedMidiOut out(false);
            juce::MidiBuffer block;
            block.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8) 100), 480);
            block.addEvent(juce::MidiMessage::noteOff(1, 60), 960);
            const juce::uint8 sysex[] = { 0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7 };
            block.addEvent(sysex, (int) sizeof(sysex), 0);

            out.pushBuffer(block, 1000.0, 48000.0);
            std::vector<std::pair<juce::MidiMessage, double>> sent;
            out.sendDue(1.0e12, [&](const juce::MidiMessage& m, double due) { sent.push_back({ m, due }); });
            expect(sent.empty(), "nothing queued with no port");

            out.armForTest();
            out.pushBuffer(block, 1000.0, 48000.0);
            out.sendDue(1.0e12, [&](const juce::MidiMessage& m, double due) { sent.push_back({ m, due }); });
            expectEquals((int) sent.size(), 2, "the SysEx is dropped");
            if (sent.size() == 2)
            {
                expect(sent[0].first.isNoteOn() && sent[1].first.isNoteOff());
                expectWithinAbsoluteError(sent[0].second, 1010.0, 1.0e-9);
                expectWithinAbsoluteError(sent[1].second, 1020.0, 1.0e-9);
            }
        }

        beginTest("Round trip: mu-link's clock out into MidiClockSync gives the server's beat after Start and Continue");
        {
            constexpr int kBlockFrames = 512;
            constexpr double kRate = 48000.0;
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(kRate, kBlockFrames, 126.0);
            MidiClockOut clockOut(false);
            clockOut.armForTest();
            OutputBuffers out(2, kBlockFrames);

            // Run the server: play from the top, stop at block 120, resume (off the sixteenth grid)
            // at block 130, 120 more blocks. Record each block's published beat and queue its MIDI.
            std::vector<double> serverBeat;
            const int numBlocks = 250;
            for (int b = 0; b < numBlocks; ++b)
            {
                if (b == 0)   engine.setPlaying(true);
                if (b == 120) engine.setPlaying(false);
                if (b == 130) engine.setPlaying(true);
                const auto st = engine.renderBlock(out.data(), 2, kBlockFrames);
                serverBeat.push_back(readTransport(mem.transport()).ppqPosition);
                clockOut.emit((double) b * kBlockFrames * 1000.0 / kRate, st.transportBytes, st.numTransportBytes,
                              st.pulseOffsets, st.numPulseOffsets, (int) st.midiPulsesInBlock, kBlockFrames, kRate);
            }

            // Bucket the sent messages into the receiver's blocks by their due sample.
            std::vector<juce::MidiBuffer> blocks((size_t) numBlocks);
            clockOut.sendDue(1.0e12, [&](const juce::MidiMessage& m, double dueMs)
            {
                const auto sample = (juce::int64) std::llround(dueMs * kRate / 1000.0);
                const auto idx = (size_t) (sample / kBlockFrames);
                if (idx < blocks.size()) blocks[idx].addEvent(m, (int) (sample % kBlockFrames));
            });

            // Feed the receiver and compare its block-start beat with the server's.
            MidiClockSync sync;
            sync.setEnabled(true);
            sync.setMessages(2);
            double worstStart = 0.0, worstSettled = 0.0, atStart = -1.0, atResume = -1.0;
            for (int b = 0; b < numBlocks; ++b)
            {
                const double beat = sync.process(blocks[(size_t) b], kBlockFrames, kRate);
                if (b == 0)   atStart  = beat - serverBeat[0];
                if (b == 130) atResume = beat - serverBeat[130];
                if (b < 120 || b > 135)   // while stopped the server holds its beat; compare the playing blocks
                {
                    const double err = std::abs(beat - serverBeat[(size_t) b]);
                    worstStart = juce::jmax(worstStart, err);
                    if (b >= 20 && (b < 120 || b >= 150)) worstSettled = juce::jmax(worstSettled, err);
                }
            }
            logMessage("  round trip: worst beat error " + juce::String(worstStart, 5) + ", settled " + juce::String(worstSettled, 5));
            expectWithinAbsoluteError(atStart,  0.0, 1.0e-9, "after Start the receiver is on the server's beat (tick 0)");
            expectWithinAbsoluteError(atResume, 0.0, 1.0e-9, "after Continue the receiver is on the located beat");
            expectLessOrEqual(worstSettled, 0.002, "settled beat error between server and receiver");
            expectLessOrEqual(worstStart, 1.0 / 24.0, "beat error from the first block");
        }

        beginTest("MIDI clock out keeps transport messages ahead of the block's pulses");
        {
            MidiClockOut clockOut(false);
            clockOut.armForTest();
            const std::uint8_t transport[] = { 0xF2, 9, 0, 0xFB };
            const int offsets[] = { 100 };
            clockOut.emit(0.0, transport, 4, offsets, 1, 1, 512, 48000.0);
            std::vector<juce::MidiMessage> sent;
            clockOut.sendDue(1.0e12, [&](const juce::MidiMessage& m, double) { sent.push_back(m); });
            expectEquals((int) sent.size(), 3);
            if (sent.size() == 3)
            {
                expect(sent[0].isSongPositionPointer() && sent[0].getSongPositionPointerMidiBeat() == 9, "SPP first");
                expect(sent[1].isMidiContinue(), "then Continue");
                expect(sent[2].isMidiClock(), "then the pulse");
            }
        }

        beginTest("a re-prepare (device or MIDI-out change) keeps the tempo and song position");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 512, 120.0);
            engine.setPlaying(true);
            OutputBuffers out(2, 512);
            for (int b = 0; b < 40; ++b) engine.renderBlock(out.data(), 2, 512);   // beat 0.853
            engine.setTempo(140.0);
            engine.renderBlock(out.data(), 2, 512);                                 // beat 0.880
            engine.prepare(48000.0, 512, 120.0);   // the device restart passes the stored start tempo
            engine.setTempo(140.0);                // AudioServer passes its kept tempo; the UI's stands
            const auto st = engine.renderBlock(out.data(), 2, 512);
            const auto t = readTransport(mem.transport());
            expectWithinAbsoluteError(t.ppqPosition, 0.75, 1.0e-9, "position kept, snapped to its sixteenth");
            expectWithinAbsoluteError(t.tempoBpm, 140.0, 1.0e-9, "tempo kept");
            expect(st.numTransportBytes == 5 && st.transportBytes[0] == 0xF2 && st.transportBytes[3] == 0xFB,
                   "the new port is located and continued");
        }

        beginTest("external MIDI clock: a Song Position then a Start in one block starts from the top");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            MidiClockEstimator est;
            engine.attachMidiClock(&est);
            engine.setClockSource(ClockSource::ExternalMidi);
            engine.prepare(48000.0, 512, 120.0);
            OutputBuffers out(2, 512);
            est.onSongPosition(64);
            est.onStart();
            double tm = 0.0;
            for (int i = 0; i < 3; ++i) { est.onClockPulse(tm); tm += 0.5 / 24.0; }
            const auto st = engine.renderBlock(out.data(), 2, 512);
            expectWithinAbsoluteError(readTransport(mem.transport()).ppqPosition, 0.0, 1.0e-9, "Start wins");
            expect(st.numTransportBytes == 2 && st.transportBytes[0] == 0xFA, "Start sent");
        }

        beginTest("reaps a client whose heartbeat freezes (died without detaching)");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 512, 120.0);
            engine.setPlaying(true);

            // Simulate a client that attached then died: slot active, heartbeat set once
            // and never advanced again.
            mem.registry().slots[0].active.store(1);
            mem.registry().slots[0].heartbeat.store(777);

            OutputBuffers out(2, 512);
            bool reaped = false;
            // Threshold is 2 s = 96000 frames ≈ 188 blocks of 512; run well past it.
            for (int b = 0; b < 300 && ! reaped; ++b)
                if (engine.renderBlock(out.data(), 2, 512).reapedClients > 0)
                    reaped = true;

            expect(reaped, "zombie slot was never reaped");
            expectEquals((int) mem.registry().slots[0].active.load(), 0);
        }

        beginTest("does not reap a client whose heartbeat keeps advancing");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 512, 120.0);
            engine.setPlaying(true);

            mem.registry().slots[0].active.store(1);

            OutputBuffers out(2, 512);
            for (int b = 0; b < 300; ++b)
            {
                mem.registry().slots[0].heartbeat.store((std::uint64_t) (b + 1));   // alive
                engine.renderBlock(out.data(), 2, 512);
            }
            expectEquals((int) mem.registry().slots[0].active.load(), 1);   // never reaped
        }

        beginTest("mixer: per-client gain scales, mute silences");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 64, 120.0);
            engine.setPlaying(true);

            // Slot 0 active with a constant 1.0 stereo block in its ring.
            mem.registry().slots[0].active.store(1);
            std::vector<float> in(64 * kMaxChannels, 1.0f);
            mem.ring(0).writeFrames(in.data(), 64);

            engine.setClientGain(0, 0.5f);
            OutputBuffers out(2, 64);
            engine.renderBlock(out.data(), 2, 64);
            expectWithinAbsoluteError(out.storage[0][0], 0.5f, 1.0e-6f);   // 1.0 x 0.5 gain

            // Refill (the block was consumed) and mute: it falls across one block, then silence.
            mem.ring(0).writeFrames(in.data(), 64);
            engine.setClientMute(0, true);
            engine.renderBlock(out.data(), 2, 64);
            float last = 0.5f, biggestStep = 0.0f;
            for (int i = 0; i < 64; ++i) { biggestStep = std::max(biggestStep, std::fabs(out.storage[0][(size_t) i] - last)); last = out.storage[0][(size_t) i]; }
            expect(biggestStep < 0.5f / 64.0f + 1.0e-5f, "a mute falls in even steps: " + juce::String(biggestStep, 4));
            mem.ring(0).writeFrames(in.data(), 64);
            engine.renderBlock(out.data(), 2, 64);
            expectWithinAbsoluteError(out.storage[0][0], 0.0f, 1.0e-6f);
        }

        beginTest("mixer: faders and the master inserts do not click on a low, sounding note");
        {
            const auto check = [this](const juce::String& what, auto&& before, auto&& change)
            {
                MuLinkServerMemory mem;
                expect(mem.create(), "server memory failed");
                ServerEngine engine;
                engine.attachMemory(&mem);
                engine.prepare(48000.0, 256, 120.0);
                engine.setPlaying(true);
                mem.registry().slots[0].active.store(1);
                before(engine);
                std::vector<float> all;
                double phase = 0.0;
                OutputBuffers out(2, 256);
                for (int b = 0; b < 120; ++b)
                {
                    if (b == 60) change(engine);
                    std::vector<float> in(256 * kMaxChannels);
                    for (int i = 0; i < 256; ++i, phase += 60.0 / 48000.0)
                        for (int c = 0; c < kMaxChannels; ++c) in[(size_t) (i * kMaxChannels + c)] = 0.4f * (float) std::sin(juce::MathConstants<double>::twoPi * phase);
                    mem.ring(0).writeFrames(in.data(), 256);
                    engine.renderBlock(out.data(), 2, 256);
                    all.insert(all.end(), out.storage[0].begin(), out.storage[0].begin() + 256);
                }
                // Some inserts are bright themselves: then the change may be no brighter than they were.
                const double db = mu_click::clickDb(all, 48000.0, 60 * 256);
                const double before2k = mu_click::clickDb({ all.begin(), all.begin() + 60 * 256 }, 48000.0, 40 * 256);
                logMessage(what + ": click " + juce::String(db, 1) + " dB, before it " + juce::String(before2k, 1) + " dB");
                expect(db < -42.0 || db < before2k + 2.0, what + ": " + juce::String(db, 1) + " dB, before it " + juce::String(before2k, 1) + " dB");
            };
            const auto nothing = [](ServerEngine&) {};
            const auto dry = [](ServerEngine& e) { e.setMasterInsertAlgo(0, 0); };
            check("client fader", nothing, [](ServerEngine& e) { e.setClientGain(0, 0.1f); });
            check("client mute",  nothing, [](ServerEngine& e) { e.setClientMute(0, true); });
            check("master fader", nothing, [](ServerEngine& e) { e.setMasterGain(0.2f); });
            for (int algo = 1; algo < InsertProcessor::kNumInsertAlgos; ++algo)
                check("insert " + juce::String(algo) + " to None",
                      [algo](ServerEngine& e) { e.setMasterInsertAlgo(0, algo); for (int k = 0; k < 4; ++k) e.setMasterInsertParam(0, k, 0.7f); }, dry);
        }

        beginTest("a client that runs short, or leaves, on a low sounding note does not click, and fades back in");
        for (const bool leaves : { false, true })
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 256, 120.0);
            engine.setPlaying(true);
            mem.registry().slots[0].active.store(1);
            std::vector<float> all;
            OutputBuffers out(2, 256);
            for (int b = 0; b < 100; ++b)
            {
                const bool gone = b >= 60 && b < 64;
                if (leaves) mem.registry().slots[0].active.store(gone ? 0u : 1u);
                std::vector<float> in(256 * kMaxChannels);
                for (int i = 0; i < 256; ++i)
                    for (int c = 0; c < kMaxChannels; ++c)
                        in[(size_t) (i * kMaxChannels + c)] = 0.4f * (float) std::cos(juce::MathConstants<double>::twoPi * 60.0 * (b * 256 + i) / 48000.0);
                if (! gone) mem.ring(0).writeFrames(in.data(), b == 59 && ! leaves ? 100 : 256);
                engine.renderBlock(out.data(), 2, 256);
                all.insert(all.end(), out.storage[0].begin(), out.storage[0].begin() + 256);
            }
            const double db = mu_click::clickDb(all, 48000.0, 58 * 256);
            logMessage(juce::String(leaves ? "client leaves" : "client runs short") + ": click " + juce::String(db, 1) + " dB");
            expect(db < (leaves ? -20.0 : -30.0), juce::String(db, 1) + " dB");
        }

        beginTest("a flooded MIDI out drops notes but never their note-offs");
        {
            mu_core::TimedMidiOut midiOut(false);
            midiOut.armForTest();
            const juce::uint8 on[] = { 0x90, 60, 100 }, off[] = { 0x80, 60, 0 }, offAsOn[] = { 0x90, 61, 0 };
            for (int i = 0; i < 2000; ++i) midiOut.push(0.0, on, 3);
            for (int i = 0; i < 100; ++i) { midiOut.push(1.0, off, 3); midiOut.push(1.0, offAsOn, 3); }
            int offs = 0;
            midiOut.sendDue(2.0, [&](const juce::MidiMessage& m, double) { if (m.isNoteOff()) ++offs; });
            expectEquals(offs, 200);
        }

        beginTest("mixer: solo isolates the soloed client");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 64, 120.0);
            engine.setPlaying(true);

            mem.registry().slots[0].active.store(1);
            mem.registry().slots[1].active.store(1);
            std::vector<float> a(64 * kMaxChannels, 1.0f), b(64 * kMaxChannels, 0.3f);
            mem.ring(0).writeFrames(a.data(), 64);
            mem.ring(1).writeFrames(b.data(), 64);

            engine.setClientSolo(1, true);   // only slot 1 audible
            OutputBuffers out(2, 64);
            engine.renderBlock(out.data(), 2, 64);
            expectWithinAbsoluteError(out.storage[0][0], 0.3f, 1.0e-6f);   // slot 0 excluded
        }

        beginTest("master safety soft-clip keeps a hot signal under full scale");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 64, 120.0);
            engine.setPlaying(true);

            // A grossly over-unity client (2.0) must not produce > 1.0 on the master.
            mem.registry().slots[0].active.store(1);
            std::vector<float> hot(64 * kMaxChannels, 2.0f);
            mem.ring(0).writeFrames(hot.data(), 64);

            OutputBuffers out(2, 64);
            engine.renderBlock(out.data(), 2, 64);
            expect(out.storage[0][0] <= 1.0f, "soft-clip let the master exceed full scale");
            expect(out.storage[0][0] >  0.9f, "soft-clip should still pass near full scale");

            // And a normal-level signal (0.5) passes through untouched (below the knee).
            mem.registry().slots[0].active.store(0);
            for (int b = 0; b < 2; ++b) engine.renderBlock(out.data(), 2, 64);   // let slot meter fall
            mem.registry().slots[1].active.store(1);
            std::vector<float> norm(64 * kMaxChannels, 0.5f);
            for (int b = 0; b < 3; ++b)   // a client fades in over its first 128 frames
            {
                mem.ring(1).writeFrames(norm.data(), 64);
                engine.renderBlock(out.data(), 2, 64);
            }
            expectWithinAbsoluteError(out.storage[0][0], 0.5f, 1.0e-6f);   // transparent below knee
        }

        beginTest("MIDI clock estimator tracks tempo + transport (external-clock slave)");
        {
            MidiClockEstimator est;
            expect(! est.isRunning(), "should begin stopped");

            est.onStart();
            expect(est.isRunning(), "Start (0xFA) -> running");
            expect(est.consumeReset(), "Start requests a position reset");
            expect(! est.consumeReset(), "reset is consumed exactly once");

            // 24-ppqn pulses at 120 BPM: quarter = 0.5 s, so a pulse every 0.5/24 s.
            double t = 0.0;
            const double pulse120 = 0.5 / 24.0;
            for (int i = 0; i < 80; ++i) { est.onClockPulse(t); t += pulse120; }
            expectWithinAbsoluteError(est.bpm(), 120.0, 0.5);

            // Speed up to 140 BPM - the smoothed estimate tracks toward it (jitter-free input).
            const double pulse140 = (60.0 / 140.0) / 24.0;
            for (int i = 0; i < 300; ++i) { est.onClockPulse(t); t += pulse140; }
            expectWithinAbsoluteError(est.bpm(), 140.0, 1.0);

            est.onStop();
            expect(! est.isRunning(), "Stop (0xFC) -> stopped");
        }

        beginTest("renderBlock tolerates a block larger than the prepared max");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            engine.prepare(48000.0, 64, 120.0);   // de-interleave scratch sized for 64 frames
            engine.setPlaying(true);

            mem.registry().slots[0].active.store(1);
            std::vector<float> in(64 * kMaxChannels, 0.25f);
            mem.ring(0).writeFrames(in.data(), 64);

            // The device hands us a BIGGER block than was prepared - must not overrun the
            // scratch. The available client frames sum in; the rest stays clean silence.
            OutputBuffers out(2, 256);
            auto st = engine.renderBlock(out.data(), 2, 256);
            expectEquals(st.activeClients, 1);
            expectWithinAbsoluteError(out.storage[0][0],   0.25f, 1.0e-6f);
            expectWithinAbsoluteError(out.storage[0][120], 0.0f,  1.0e-6f);   // beyond the prepared max
        }

        beginTest("external MIDI clock: a stalled stream stops the transport");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            MidiClockEstimator est;
            engine.attachMidiClock(&est);
            engine.setClockSource(ClockSource::ExternalMidi);
            engine.prepare(48000.0, 512, 120.0);

            est.onStart();
            double t = 0.0; const double pulse = 0.5 / 24.0;   // 120 BPM
            for (int i = 0; i < 10; ++i) { est.onClockPulse(t); t += pulse; }

            OutputBuffers out(2, 512);
            engine.renderBlock(out.data(), 2, 512);            // fresh pulses -> running
            expectEquals((int) readTransport(mem.transport()).playing, 1, "should be playing while clock is live");

            // No further pulses arrive (cable pulled, no 0xFC). After > 0.5 s of frames the
            // stall watchdog stops the transport rather than coasting forever at last tempo.
            for (int b = 0; b < 60; ++b) engine.renderBlock(out.data(), 2, 512);   // ≈ 0.64 s
            expectEquals((int) readTransport(mem.transport()).playing, 0, "stalled external clock should stop the transport");
        }

        beginTest("external MIDI clock: a Song Position Pointer while stopped locates the transport");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            MidiClockEstimator est;
            engine.attachMidiClock(&est);
            engine.setClockSource(ClockSource::ExternalMidi);
            engine.prepare(48000.0, 512, 120.0);
            OutputBuffers out(2, 512);

            est.onStart();
            est.onStop();
            est.onSongPosition(16);                              // sixteenth 16 = beat 4
            engine.renderBlock(out.data(), 2, 512);
            expectWithinAbsoluteError(readTransport(mem.transport()).ppqPosition, 4.0, 1.0e-9, "located to beat 4");

            est.onContinue();
            est.onSongPosition(32);                              // while running: ignored
            double t = 0.0;
            for (int i = 0; i < 4; ++i) { est.onClockPulse(t); t += 0.5 / 24.0; }
            engine.renderBlock(out.data(), 2, 512);
            expectWithinAbsoluteError(readTransport(mem.transport()).ppqPosition, 4.0, 1.0e-9, "Continue resumes from the locate");
        }

        beginTest("clock lamp hysteresis: Drifting above 1/48 beat, Locked again only below 1/96 beat");
        {
            expect(! nextDriftingState(false, 0.0), "locked at zero error");
            expect(! nextDriftingState(false, kDriftThresholdBeats), "exactly 1/48 beat is still locked");
            expect(nextDriftingState(false, kDriftThresholdBeats + 1.0e-6), "just above 1/48 drifts");
            // Between the two thresholds the state holds, whichever side it came from.
            const double between = 0.5 * (kDriftThresholdBeats + kRelockThresholdBeats);
            expect(! nextDriftingState(false, between), "a locked grid between the thresholds stays locked");
            expect(nextDriftingState(true, between), "a drifting grid between the thresholds stays drifting");
            expect(nextDriftingState(true, kRelockThresholdBeats), "exactly 1/96 beat is not yet below it");
            expect(! nextDriftingState(true, kRelockThresholdBeats - 1.0e-6), "below 1/96 beat re-locks");
            expectWithinAbsoluteError(kDriftThresholdBeats, 1.0 / 48.0, 1.0e-12);
            expectWithinAbsoluteError(kRelockThresholdBeats, 1.0 / 96.0, 1.0e-12);

            // A sequence that crosses both thresholds and wobbles near each of them.
            const double errors[] = { 0.0, 0.015, 0.020, 0.022, 0.019, 0.012, 0.0105, 0.0100, 0.011, 0.020, 0.0215, 0.005 };
            const bool   expected[] = { false, false, false, true, true, true, true, false, false, false, true, false };
            bool state = false;
            for (std::size_t i = 0; i < std::size(errors); ++i)
            {
                state = nextDriftingState(state, errors[i]);
                expect(state == expected[i], "sequence step " + juce::String((int) i));
            }
        }

        beginTest("external clock: the phase error is published, Drifting after a jump and Locked once re-aligned");
        {
            MuLinkServerMemory mem;
            expect(mem.create(), "server memory failed");
            ServerEngine engine;
            engine.attachMemory(&mem);
            MidiClockEstimator est;
            engine.attachMidiClock(&est);
            engine.setClockSource(ClockSource::ExternalMidi);
            constexpr int blockFrames = 250;                  // 120 BPM at 48 kHz: a pulse every 1000 frames = 4 blocks
            engine.prepare(48000.0, blockFrames, 120.0);
            OutputBuffers out(2, blockFrames);

            expect(! engine.externalDrifting(), "not drifting before any clock");
            est.onStart();
            double tm = 0.0;
            auto runPulses = [&](int numPulses, bool& sawDrifting)
            {
                for (int p = 0; p < numPulses; ++p)
                {
                    est.onClockPulse(tm); tm += 0.5 / 24.0;
                    for (int b = 0; b < 4; ++b)
                    {
                        engine.renderBlock(out.data(), 2, blockFrames);
                        sawDrifting = sawDrifting || engine.externalDrifting();
                    }
                }
            };

            bool sawDrifting = false;
            runPulses(200, sawDrifting);                       // steady clock: the grid settles
            expect(! engine.externalDrifting(), "locked on a steady clock");
            expect(engine.externalPhaseErrorBeats() < (float) kRelockThresholdBeats, "small error when locked");

            // The source jumps ahead by six pulses (a quarter beat): the servo is far off its grid.
            sawDrifting = false;
            for (int p = 0; p < 6; ++p) { est.onClockPulse(tm); tm += 0.5 / 24.0; }
            float peakError = 0.0f;
            for (int p = 0; p < 10; ++p)                       // a few pulses on: the averaged error builds up
            {
                runPulses(1, sawDrifting);
                peakError = std::max(peakError, engine.externalPhaseErrorBeats());
            }
            expect(sawDrifting, "drifting after the jump");
            expect(peakError > (float) kDriftThresholdBeats, "the published error rose above the tolerance");

            runPulses(400, sawDrifting);                       // the servo pulls the grid back
            expect(! engine.externalDrifting(), "locked again once re-aligned");

            // A stopped transport has nothing to be off.
            est.onStop();
            engine.renderBlock(out.data(), 2, blockFrames);
            expect(! engine.externalDrifting(), "not drifting while stopped");
            expectEquals(engine.externalPhaseErrorBeats(), 0.0f);
        }

        // A synthetic external clock at `bpm` (a pulse every 120000 / bpm frames at 48 kHz) feeding a headless
        // engine in blocks of any size: every pulse that has already happened is fed before the next block.
        struct ExtRig
        {
            ExtRig(double bpmIn, int blockFramesIn, int offsetMs) : bpm(bpmIn), frames(blockFramesIn), out(2, blockFramesIn)
            {
                mem.create();
                engine.attachMemory(&mem);
                engine.attachMidiClock(&est);
                engine.setClockSource(ClockSource::ExternalMidi);
                engine.setSyncOffsetMs(offsetMs);
                engine.prepare(48000.0, blockFramesIn, bpmIn);
                est.onStart();
            }
            // Renders blocks until `untilFrame`; returns the largest one-block beat advance over the expected one.
            double run(long long untilFrame, bool* sawDrifting = nullptr)
            {
                double worst = 0.0;
                const double pulseFrames = 120000.0 / bpm;
                while (pos < untilFrame)
                {
                    while (nextPulse <= (double) pos) { est.onClockPulse((nextPulse + shift) / 48000.0); nextPulse += pulseFrames; }
                    const double before = engine.transportClock().beats();
                    engine.renderBlock(out.data(), 2, frames);
                    const double adv = engine.transportClock().beats() - before;
                    worst = std::max(worst, adv / (bpm / 60.0 * frames / 48000.0));
                    if (sawDrifting != nullptr && engine.externalDrifting()) *sawDrifting = true;
                    pos += frames;
                }
                return worst;
            }
            // The source jumps ahead: `n` extra pulses arrive at once, and its timeline moves on by as many.
            void jumpAhead(int n)
            {
                const double pulseFrames = 120000.0 / bpm;
                for (int i = 0; i < n; ++i) { est.onClockPulse((nextPulse + shift) / 48000.0); shift += pulseFrames; }
            }
            double bpm; int frames; double shift = 0.0;
            MuLinkServerMemory mem; ServerEngine engine; MidiClockEstimator est; OutputBuffers out;
            long long pos = 0; double nextPulse = 0.0;
        };

        beginTest("external clock: a steady clock stays Locked at small and large block sizes");
        for (const int blockFrames : { 64, 512, 2048, 4096 })
        {
            auto rig = std::make_unique<ExtRig>(120.0, blockFrames, 0);
            rig->run(96000);                                   // two seconds: the grid settles
            bool sawDrifting = false;
            rig->run(96000 + 192000, &sawDrifting);            // four more seconds of a steady clock
            expect(! sawDrifting, "block " + juce::String(blockFrames) + ": no Drifting on a steady clock");
            expect(! rig->engine.externalDrifting(), "block " + juce::String(blockFrames) + ": Locked");
        }

        beginTest("external clock: a two-beat jump of the source re-aligns by a locate and is Locked within a few blocks");
        {
            auto rig = std::make_unique<ExtRig>(120.0, 250, 0);
            rig->run(96000);
            rig->jumpAhead(48);                                // the source jumps 2 beats ahead
            bool sawDrifting = false;
            rig->run(rig->pos + 250 * 3, &sawDrifting);        // the jump block flashes at most; then the average restarts
            bool laterDrifting = false;
            rig->run(rig->pos + 250 * 8, &laterDrifting);
            expect(! laterDrifting && ! rig->engine.externalDrifting(), "Locked a few blocks after the jump");
        }

        beginTest("external clock: +250 ms leads the beat by half a beat two beats after Start, and a mid-play change slews");
        {
            auto base = std::make_unique<ExtRig>(120.0, 250, 0);
            auto lead = std::make_unique<ExtRig>(120.0, 250, 250);
            base->run(48000);
            lead->run(48000);                                  // two beats after Start
            expectWithinAbsoluteError(lead->engine.transportClock().beats() - base->engine.transportClock().beats(), 0.5, 0.02,
                                      "the offset is applied from the first servoed block, not closed at 10% per block");

            // A mid-play change at 240 BPM moves the target by a whole beat: it slews (no jump, no over-long block).
            auto ref  = std::make_unique<ExtRig>(240.0, 250, 0);
            auto step = std::make_unique<ExtRig>(240.0, 250, 0);
            ref->run(96000);
            step->run(96000);
            step->engine.setSyncOffsetMs(250);
            const double worst = step->run(96000 + 6 * 48000);
            ref->run(96000 + 6 * 48000);
            expect(worst < 1.15, "no block advanced by more than its own length plus the slew cap (no jump)");
            expectWithinAbsoluteError(step->engine.transportClock().beats() - ref->engine.transportClock().beats(), 1.0, 0.03,
                                      "the whole beat is applied by the slew");
        }
    }
};

static ServerEngineTest serverEngineTest;

#endif // _WIN32
