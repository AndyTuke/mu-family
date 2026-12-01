// Track::render on the audio path, outside the processor's block driver: each engine at every call size, a
// Rumble reading its source through RenderContext::peer (and silence for an absent, priority-1 or removed
// source), the engine swap a parameter change makes (built on the calling thread, never inside render), and
// the RumbleEngine's own tail handling (cleared by reset, skipped once a silent feed has let it die away).
// Formerly GrooveVoicesTests: the per-slot engine owner is gone, each Track holds its one engine.

// This translation unit carries the allocation probe's global operator new / delete (test executable only).
#define MU_ALLOCATION_PROBE_DEFINE_OPERATORS
#include "Plugin/MuOnLimits.h"
#include "Plugin/PluginProcessor.h"
#include "Tests/ProcessorSeamHelpers.h"
#include "Tests/AllocationProbe.h"   // mu-core: heap activity inside a scope
#include "Tests/GoldenRender.h"      // mu-core: MockHost
#include "Sequencer/StepRepeats.h"

#include <thread>

namespace
{
    using namespace mu_on;

    float rmsOf(const juce::AudioBuffer<float>& b, int n)
    {
        double sum = 0.0;
        for (int c = 0; c < b.getNumChannels(); ++c)
            for (int i = 0; i < n; ++i) { const double v = b.getReadPointer(c)[i]; sum += v * v; }
        return (float) std::sqrt(sum / juce::jmax(1, n * b.getNumChannels()));
    }

    bool allFinite(const juce::AudioBuffer<float>& b, int n)
    {
        for (int c = 0; c < b.getNumChannels(); ++c)
            for (int i = 0; i < n; ++i)
                if (! std::isfinite(b.getReadPointer(c)[i])) return false;
        return true;
    }

    // A decaying low burst standing in for a kick.
    void fillBurst(juce::AudioBuffer<float>& b, int n)
    {
        for (int c = 0; c < b.getNumChannels(); ++c)
            for (int i = 0; i < n; ++i)
                b.setSample(c, i, std::sin(0.02f * (float) i) * std::exp(-0.004f * (float) i));
    }

    // A playing call of `n` frames for `slot`, starting at absolute frame `frame` (120 BPM).
    mu_core::RenderContext callAt(int slot, juce::int64 frame, int n, double sr, int prepared,
                                  const mu_core::PeerTap* peers = nullptr)
    {
        auto c = mu_core::makeRenderContext();
        c.sampleRate = sr;
        c.blockSize = n;
        c.preparedBlockSize = prepared;
        c.slot = slot;
        c.bpm = 120.0;
        c.beatsPerSample = 2.0 / sr;
        c.startBeat = (double) frame * c.beatsPerSample;
        c.callBeats = (double) n * c.beatsPerSample;
        c.playing = 1;
        c.peers = peers;
        c.numPeers = peers != nullptr ? mu_on::kLimits.layers : 0;
        return c;
    }

    // Appends channel 0's pre-mixer stream as the mixer receives it (sized up front: nothing allocates while rendering).
    struct Channel0Tap : MixerEngine::ChannelTap
    {
        explicit Channel0Tap(int frames) { buf.setSize(2, frames); buf.clear(); }
        void capture(int ch, const juce::AudioBuffer<float>& b, int n) noexcept override
        {
            if (ch != 0) return;
            const int len = juce::jmin(n, buf.getNumSamples() - written);
            for (int c = 0; c < 2 && c < b.getNumChannels(); ++c)
                if (len > 0) juce::FloatVectorOperations::copy(buf.getWritePointer(c) + written, b.getReadPointer(c), len);
            written += juce::jmax(0, len);
        }
        juce::AudioBuffer<float> buf;
        int written = 0;
    };

    // Track 0's stream through the real processor, prepared for and played in host blocks of `block`, `total` frames
    // from beat 0 at `bpm`; `setup` sets the engine, its knobs and the row. Deterministic noise, so two runs compare.
    template <typename Setup>
    juce::AudioBuffer<float> renderTrack0(Setup&& setup, double bpm, int block, int total)
    {
        constexpr double sr = 48000.0;
        mu_seam_test::TempStorage storage;
        mu_seam_test::ScopedEnvVar deterministic("MU_DETERMINISTIC_NOISE", "1");
        mu_on::PluginProcessor p;
        mu_golden::MockHost host;
        host.bpm = bpm;
        p.setPlayHead(&host);
        p.setRateAndBufferSizeDetails(sr, block);
        p.prepareToPlay(sr, block);
        setup(p);
        Channel0Tap tap(total);
        p.setChannelTapForTest(&tap);
        juce::AudioBuffer<float> buf(2, block);
        // Play the blocks back to back, the host's beat advancing with each.
        for (int pos = 0; pos < total; pos += block)
        {
            juce::MidiBuffer midi;
            host.timeInSamples = pos;
            buf.clear();
            p.processBlock(buf, midi);
            host.ppq += (double) block * bpm / (60.0 * sr);
        }
        p.setChannelTapForTest(nullptr);
        p.setPlayHead(nullptr);
        p.releaseResources();
        return tap.buf;
    }

    // A row with only `steps` on (every other step off).
    void onlySteps(mu_on::StepRow& row, std::initializer_list<int> steps)
    {
        for (int s = 0; s < mu_on::StepRow::kMaxSteps; ++s) row.setOn(s, false);
        for (int s : steps) row.setOn(s, true);
    }

    // The largest difference between two streams over their first n frames, both sides.
    float largestDifference(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b, int n)
    {
        float worst = 0.0f;
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < n; ++i) worst = juce::jmax(worst, std::abs(a.getSample(c, i) - b.getSample(c, i)));
        return worst;
    }
}

class TrackRenderTest : public juce::UnitTest
{
public:
    TrackRenderTest() : juce::UnitTest("mu-on Track render", "Engine") {}

    void runTest() override
    {
        using namespace mu_seam_test;
        constexpr double sr = 48000.0;
        constexpr int    prepared = 512;

        beginTest("every engine renders finite audio at call sizes 1, 64 and 512, and the Kick sounds on its step");
        {
            TempStorage storage;
            PluginProcessor p;
            for (int i = 1; i < 5; ++i) p.addLayer();   // Kick, Bass, Hat, Snare, Rumble (on the Kick)
            for (int i = 0; i < 5; ++i) p.getTrack(i).prepare(sr, prepared);
            juce::AudioBuffer<float> out(2, prepared);
            for (int s = 0; s < 5; ++s)
            {
                for (int e = 0; e < kNumEngineTypes; ++e)
                    expect(p.getTrack(s).holdsEngine(engineFromIndex(e)), "track " + juce::String(s) + " holds every engine, prepared");
                expectEquals(p.getTrack(s).renderPriority(), s == 4 ? 1 : 0, "only the Rumble renders after its peers");
            }
            juce::int64 frame = 0;
            for (const int n : { 1, 64, 512, 512 })
            {
                for (int s = 0; s < 5; ++s)
                {
                    out.clear();
                    p.getTrack(s).render(callAt(s, frame, n, sr, prepared), out, n);
                    expect(allFinite(out, n), "track " + juce::String(s) + " finite at call size " + juce::String(n));
                }
                frame += n;
            }
            // Frames 577..1088 hold the Kick's step 0 tail (it fired at frame 0 of the first call).
            out.clear();
            p.getTrack(0).render(callAt(0, frame, prepared, sr, prepared), out, prepared);
            expect(rmsOf(out, prepared) > 1.0e-4f, "the kick sounds");
            expect(p.getTrack(0).triggers.load() >= 1, "and its step counted a trigger");
        }

        beginTest("a Rumble processes its source's block through the peer table, and silence for any source that is not a peer");
        {
            TempStorage storage;
            PluginProcessor p;
            for (int i = 1; i < 5; ++i) p.addLayer();
            auto& rumble = p.getTrack(4);
            rumble.prepare(sr, prepared);
            setParam(p.apvts, layerParamId(4, "src"), 0.0f);

            juce::AudioBuffer<float> source(2, prepared), out(2, prepared);
            fillBurst(source, prepared);
            std::array<mu_core::PeerTap, mu_on::kLimits.layers> peers {};
            peers[0] = { { source.getReadPointer(0), source.getReadPointer(1) }, 1, 0 };

            float peak = 0.0f;
            for (int b = 0; b < 8; ++b)
            {
                out.clear();
                rumble.render(callAt(4, b * prepared, prepared, sr, prepared, peers.data()), out, prepared);
                peak = juce::jmax(peak, rmsOf(out, prepared));
            }
            expect(peak > 1.0e-4f, "the Rumble sounds from its source peer");

            // A source the driver did not publish (not live, a priority-1 track, a removed one): silence in, and the
            // chain is skipped once the tail is spent.
            for (const int src : { 7, 4, 1 })
            {
                setParam(p.apvts, layerParamId(4, "src"), (float) src);
                float late = 1.0f;
                for (int b = 0; b < (int) (10.0 * sr / prepared); ++b)
                {
                    out.clear();
                    rumble.render(callAt(4, (8 + b) * prepared, prepared, sr, prepared, peers.data()), out, prepared);
                    late = rmsOf(out, prepared);
                }
                expectEquals(late, 0.0f, "no output once the tail has gone, source " + juce::String(src));
                setParam(p.apvts, layerParamId(4, "src"), 0.0f);
                for (int b = 0; b < 4; ++b)
                {
                    out.clear();
                    rumble.render(callAt(4, b * prepared, prepared, sr, prepared, peers.data()), out, prepared);
                }
                expect(rmsOf(out, prepared) > 0.0f, "and it sounds again on a published source");
            }
        }

        beginTest("an engine change switches in the call that sees it; render itself allocates and frees nothing");
        {
            TempStorage storage;
            PluginProcessor p;
            auto& t = p.getTrack(0);
            t.prepare(sr, prepared);
            juce::AudioBuffer<float> out(2, prepared);
            for (const int e : { 1, 2, 3, 4, 0 })
            {
                setParam(p.apvts, layerParamId(0, "eng"), (float) e);
                expect(! t.syncEngine(), "an unlocked track already holds every engine: nothing to build");
                expectEquals((int) t.typeId(), (int) mu_core::LayerTypeId::Kick + e);
                out.clear();
                mu_alloc::Armed armed;
                t.render(callAt(0, 0, prepared, sr, prepared), out, prepared);
                armed.stop();
                expectEquals(armed.allocs(), 0, "no allocation in render, engine " + juce::String(e));
                expectEquals(armed.frees(), 0, "no free in render, engine " + juce::String(e));
            }
        }

        beginTest("a locked track holds only its locked engine and ignores t{N}_eng: a change from any thread builds nothing");
        {
            TempStorage storage;
            PluginProcessor p;
            auto& t = p.getTrack(0);
            t.lockEngine(EngineType::Snare);
            expect(t.syncEngine(), "locking frees the other four and builds the Snare");
            for (int e = 0; e < kNumEngineTypes; ++e)
                expect(t.holdsEngine(engineFromIndex(e)) == (e == toIndex(EngineType::Snare)), "only the Snare is held, engine " + juce::String(e));
            expect(t.engineSetting() == EngineType::Snare && t.typeId() == (int) mu_core::LayerTypeId::Snare, "the type is the locked engine");

            setParam(p.apvts, layerParamId(0, "eng"), 1.0f);   // this (the message) thread
            std::thread host([&p] { setParam(p.apvts, layerParamId(0, "eng"), 2.0f); });   // not the message thread
            host.join();
            p.flushPendingAsyncUpdates();
            expect(t.engineSetting() == EngineType::Snare, "the parameter does not change a locked track's engine");
            expect(! t.holdsEngine(EngineType::Bass) && ! t.holdsEngine(EngineType::Hat) && t.holdsEngine(EngineType::Snare), "and nothing else is built");
            expect(! t.syncEngine(), "nothing to build");
        }

        beginTest("completeSetup writes a locked track's engine into t{N}_eng (and builds it); an unlocked track's row is left alone");
        {
            TempStorage storage;
            PluginProcessor p;
            auto& t = p.getTrack(1);
            t.lockEngine(EngineType::Hat);
            setParam(p.apvts, layerParamId(1, "eng"), 4.0f);   // a stray value: Rumble
            t.completeSetup(p.apvts, 1);
            expectEquals((int) std::lround(getParam(p.apvts, layerParamId(1, "eng"))), toIndex(EngineType::Hat), "the record names the locked engine");
            expect(t.holdsEngine(EngineType::Hat), "the engine is built");

            auto& u = p.getTrack(2);
            setParam(p.apvts, layerParamId(2, "eng"), 3.0f);
            u.completeSetup(p.apvts, 2);
            expectEquals((int) std::lround(getParam(p.apvts, layerParamId(2, "eng"))), toIndex(EngineType::Snare), "an unlocked track's row stays as set");
        }

        beginTest("host automation of the engine from another thread at a step: the step sounds in that block on the new engine, "
                  "and an offline render (no deferred work) equals the realtime one");
        {
            // Three processors, one Kick track on four on the floor: the engine set to Bass from the message thread
            // (a), from another thread with no deferred work ever run (b, an offline render), and from another thread
            // with the deferred work run after every block (c, realtime with the message thread's poll).
            TempStorage storage;
            struct Run { std::unique_ptr<PluginProcessor> p; mu_golden::MockHost host; juce::AudioBuffer<float> all; };
            std::array<Run, 3> runs;
            constexpr int kBlocks = 96, kN = 512, kSwitchBlock = 46;   // block 46 holds frame 24000: step 4 (beat 1)
            for (auto& r : runs)
            {
                r.p = std::make_unique<PluginProcessor>();
                r.host.bpm = 120.0;
                r.p->setPlayHead(&r.host);
                r.p->setRateAndBufferSizeDetails(sr, kN);
                r.p->prepareToPlay(sr, kN);
                r.all.setSize(2, kBlocks * kN);
            }
            for (int b = 0; b < kBlocks; ++b)
                for (size_t k = 0; k < runs.size(); ++k)
                {
                    auto& r = runs[k];
                    if (b == kSwitchBlock || b == kSwitchBlock + 20)
                    {
                        const float engine = b == kSwitchBlock ? 1.0f : 3.0f;   // Bass, then Snare
                        if (k == 0) setParam(r.p->apvts, layerParamId(0, "eng"), engine);
                        else { std::thread automation([&r, engine] { setParam(r.p->apvts, layerParamId(0, "eng"), engine); }); automation.join(); }
                    }
                    juce::AudioBuffer<float> view(r.all.getArrayOfWritePointers(), 2, b * kN, kN);
                    juce::MidiBuffer midi;
                    r.host.timeInSamples = (juce::int64) b * kN;
                    r.p->processBlock(view, midi);
                    r.host.ppq += (double) kN * 120.0 / (60.0 * sr);
                    if (k == 2) r.p->flushPendingAsyncUpdates();
                }
            bool sameB = true, sameC = true;
            for (int c = 0; c < 2; ++c)
                for (int i = 0; i < kBlocks * kN; ++i)
                {
                    sameB = sameB && runs[1].all.getSample(c, i) == runs[0].all.getSample(c, i);
                    sameC = sameC && runs[2].all.getSample(c, i) == runs[0].all.getSample(c, i);
                }
            expect(sameB, "automation from another thread, never pumped (offline), equals the message-thread change");
            expect(sameC, "and so does the realtime render that runs the deferred work");
            const int stepFrame = 24000 - kSwitchBlock * kN;
            expect(runs[1].all.getMagnitude(0, kSwitchBlock * kN + stepFrame, kN - stepFrame) > 0.01f, "the step in the switch block sounds");
            expectEquals(runs[1].p->getTrack(0).triggers.load(), runs[0].p->getTrack(0).triggers.load(), "no step was dropped");
            for (auto& r : runs) { r.p->setPlayHead(nullptr); r.p->releaseResources(); }
        }

        beginTest("C12 hold ends when the track parks: unparked with its matrix lock held, it takes the new unmodulated values");
        {
            TempStorage storage;
            PluginProcessor p;
            p.selectTrackEngine(0, EngineType::Bass);
            auto& t = p.getTrack(0);
            t.prepare(sr, prepared);
            auto& cs = t.controlSequences[0];
            cs.mode = ControlSequence::Mode::Stepped;
            cs.polarity = ControlSequence::Polarity::Unipolar;
            cs.stepValues = { 100.0f };
            const auto id = engineParamId(0, EngineType::Bass, "cut");
            const auto range = p.apvts.getParameterRange(id);
            setParam(p.apvts, id, range.convertFrom0to1(0.5f));
            ModulationAssignment a;
            a.id = "m"; a.sourceId = "cs0_output"; a.destinationId = "b.cut.prop"; a.depth = 40.0f;
            expect(t.modulationMatrix.addAssignment(a));
            juce::AudioBuffer<float> out(2, prepared);
            out.clear();
            t.render(callAt(0, 0, prepared, sr, prepared), out, prepared);
            expect(range.convertTo0to1(t.getModLive(EngineType::Bass, 2)) > 0.7f, "modulated while live");

            t.onParkedBlock(callAt(0, prepared, prepared, sr, prepared));
            setParam(p.apvts, id, range.convertFrom0to1(0.3f));                 // changed while parked
            t.modLock.store(true, std::memory_order_release);                     // the matrix is being edited
            out.clear();
            t.render(callAt(0, 2 * prepared, prepared, sr, prepared), out, prepared);
            t.modLock.store(false, std::memory_order_release);
            expectWithinAbsoluteError(range.convertTo0to1(t.getModLive(EngineType::Bass, 2)), 0.3f, 0.01f,
                                      "not the value held from before it parked");
        }

        beginTest("a stop and restart hidden in blocks an edit silenced resets a sustaining Bass (stoppedUnrendered)");
        {
            TempStorage storage;
            PluginProcessor p;
            p.selectTrackEngine(0, EngineType::Bass);
            for (int s = 1; s < 16; ++s) p.getTrack(0).row.setOn(s, false);
            p.getTrack(0).row.setOn(0, true);
            setParam(p.apvts, engineParamId(0, EngineType::Bass, "sus"), 1.0f);
            mu_golden::MockHost host;
            host.bpm = 120.0;
            p.setPlayHead(&host);
            p.setRateAndBufferSizeDetails(sr, prepared);
            p.prepareToPlay(sr, prepared);
            juce::AudioBuffer<float> buf(2, prepared);
            auto block = [&]
            {
                buf.clear();
                juce::MidiBuffer midi;
                p.processBlock(buf, midi);
                if (host.playing) host.ppq += (double) prepared * 120.0 / (60.0 * sr);
                return buf.getMagnitude(0, prepared);
            };
            float playing = 0.0f;
            for (int b = 0; b < 4; ++b) playing = block();
            expect(playing > 0.1f, "the held bass sounds");
            p.layerEditInFlight.store(true);
            host.playing = false; block();
            host.playing = true;  block();
            p.layerEditInFlight.store(false);
            float after = 0.0f;
            for (int b = 0; b < 4; ++b) after = juce::jmax(after, block());
            expectEquals(after, 0.0f, "the stop no rendered block saw still silenced the bass");
            p.setPlayHead(nullptr);
            p.releaseResources();
        }

        beginTest("RumbleEngine: reset clears the reverb tail; a spent silent feed is skipped; a returning feed plays");
        {
            RumbleEngine r;
            r.prepare(sr, prepared);
            // Drive 0, no delay taps, a fully wet reverb: the output is the reverb alone.
            r.setParams(120.0, 0.0f, 0.0f, 0.0f, 0.0f, 0.8f, 1.0f, 18000.0f, 20000.0f, 0.0f);

            juce::AudioBuffer<float> in(2, prepared), silent(2, prepared), out(2, prepared);
            fillBurst(in, prepared);
            silent.clear();

            for (int b = 0; b < 3; ++b) { out.clear(); r.render(in, out, prepared); }
            out.clear(); r.render(silent, out, prepared);
            expect(rmsOf(out, prepared) > 1.0e-6f, "a reverb tail follows the feed");
            out.clear(); r.render(silent, out, prepared);

            r.reset();
            out.clear(); r.render(silent, out, prepared);
            expectEquals(rmsOf(out, prepared), 0.0f, "nothing resurfaces after a reset");

            for (int b = 0; b < 3; ++b) { out.clear(); r.render(in, out, prepared); }
            float quiet = 1.0f;
            for (int b = 0; b < (int) (10.0 * sr / prepared); ++b)
            {
                out.clear(); r.render(silent, out, prepared, true);
                quiet = rmsOf(out, prepared);
            }
            expectEquals(quiet, 0.0f, "a silent feed ends in silence");

            out.clear(); r.render(in, out, prepared);
            expect(rmsOf(out, prepared) > 1.0e-6f, "a real feed plays again after the idle spell");
        }

        beginTest("RumbleEngine: Feedback sends the output back into the delay line (the echoes keep coming) and stays bounded");
        {
            // Dry (no reverb), one tap at 1/16 up full: without feedback the echoes of a burst end after the three taps.
            auto tailRms = [&](float feedback)
            {
                RumbleEngine r;
                r.prepare(sr, prepared);
                r.setParams(120.0, 0.0f, 1.0f, 0.0f, 0.0f, 0.5f, 0.0f, 18000.0f, 20000.0f, 0.0f, 20000.0f, feedback);
                juce::AudioBuffer<float> in(2, prepared), silent(2, prepared), out(2, prepared);
                fillBurst(in, prepared);
                silent.clear();
                out.clear(); r.render(in, out, prepared);
                const int blocksPerSecond = (int) (sr / prepared);
                float later = 0.0f;
                for (int b = 0; b < 3 * blocksPerSecond; ++b)
                {
                    out.clear(); r.render(silent, out, prepared);
                    if (b > blocksPerSecond) later = juce::jmax(later, rmsOf(out, prepared));   // after the first second
                }
                return later;
            };
            expectEquals(tailRms(0.0f), 0.0f, "no feedback: the echoes are long gone");
            expect(tailRms(0.9f) > 1.0e-4f, "feedback: the echoes are still going after a second");

            // At full Feedback with every tap up and a loud feed for 20 s, nothing runs away.
            RumbleEngine r;
            r.prepare(sr, prepared);
            r.setParams(120.0, 0.0f, 1.0f, 1.0f, 1.0f, 0.5f, 1.0f, 18000.0f, 20000.0f, 0.9f, 20000.0f, 1.0f);
            juce::AudioBuffer<float> in(2, prepared), out(2, prepared);
            fillBurst(in, prepared);
            float peak = 0.0f;
            bool finite = true;
            for (int b = 0; b < (int) (20.0 * sr / prepared); ++b)
            {
                out.clear(); r.render(in, out, prepared);
                for (int c = 0; c < 2; ++c)
                {
                    const float m = out.getMagnitude(c, 0, prepared);
                    finite = finite && std::isfinite(m);
                    peak = juce::jmax(peak, m);
                }
            }
            expect(finite && peak < 20.0f, "full feedback stays bounded (peak " + juce::String(peak, 2) + ")");
        }

        beginTest("RumbleEngine: the Feedback Filter is none at the centre, darkens the repeats to the left and thins them to the right");
        {
            // A high tone and a low tone burst, repeated through the feedback; how much of each is left in the later repeats.
            auto repeatsEnergy = [&](float filter, float freq)
            {
                RumbleEngine r;
                r.prepare(sr, prepared);
                r.setParams(120.0, 0.0f, 1.0f, 0.0f, 0.0f, 0.5f, 0.0f, 18000.0f, 20000.0f, 0.0f, 20000.0f, 0.8f, filter);
                juce::AudioBuffer<float> in(2, prepared), silent(2, prepared), out(2, prepared);
                for (int c = 0; c < 2; ++c)
                    for (int i = 0; i < prepared; ++i)
                        in.setSample(c, i, 0.5f * std::sin(juce::MathConstants<float>::twoPi * freq * (float) i / (float) sr));
                silent.clear();
                const int blocksPerSecond = (int) (sr / prepared);
                float energy = 0.0f;
                for (int b = 0; b < 2 * blocksPerSecond; ++b)
                {
                    out.clear(); r.render(b < 8 ? in : silent, out, prepared);
                    if (b > blocksPerSecond / 2) energy += rmsOf(out, prepared);
                }
                return energy;
            };
            const float highNone = repeatsEnergy(0.0f, 6000.0f), lowNone = repeatsEnergy(0.0f, 80.0f);
            expect(highNone > 0.0f && lowNone > 0.0f, "unfiltered repeats are audible");
            expect(repeatsEnergy(-0.8f, 6000.0f) < highNone * 0.25f, "left (low-pass) takes the highs out of the repeats");
            expect(repeatsEnergy(-0.8f, 80.0f) > lowNone * 0.5f, "left keeps the lows");
            expect(repeatsEnergy(0.8f, 80.0f) < lowNone * 0.25f, "right (high-pass) takes the lows out of the repeats");
            expect(repeatsEnergy(0.8f, 6000.0f) > highNone * 0.5f, "right keeps the highs");
            expectEquals(repeatsEnergy(0.01f, 6000.0f), highNone, "a nudge inside the dead zone is no filter at all");
        }

        // Several hits in one host block: each must sound at its own sample, however large the block. At 170 BPM a 1/64
        // repeat is 1059 samples apart, so a 2048 block holds two hits; block 64 never holds two, so it is the reference.
        beginTest("Kick 1/64 repeats at 170 BPM: every hit sounds at blocks of 64, 512 and 2048, and the streams agree");
        {
            constexpr double bpm = 170.0;
            constexpr int kHits = 17, kTotal = 13 * 2048;   // step 0 and its 16 repeats, inside the first beat and a half
            const double hitSpacing = step_repeats::rateBeats(7) * 60.0 / bpm * sr;   // 1/64 in samples
            auto setup = [](PluginProcessor& p)
            {
                // A short, high, undriven kick: each hit has died to a third of its level before the next, and a 420-sample
                // window covers a whole cycle, so a window's peak follows the envelope rather than the phase.
                setParam(p.apvts, engineParamId(0, EngineType::Kick, "tune"), 120.0f);
                setParam(p.apvts, engineParamId(0, EngineType::Kick, "adec"), 20.0f);
                setParam(p.apvts, engineParamId(0, EngineType::Kick, "drive"), 0.0f);
                setParam(p.apvts, layerParamId(0, "swing"), 0.0f);
                auto& row = p.getTrack(0).row;
                onlySteps(row, { 0 });
                row.setStepRepeats(0, 16);
                row.setStepRepeatRate(0, 7);   // 1/64
            };
            // A hit sounds where the window after its sample peaks above the window before it (a lost hit is the old one decaying).
            auto countOnsets = [&](const juce::AudioBuffer<float>& s)
            {
                constexpr int kWin = 420;
                int found = 0;
                for (int k = 0; k < kHits; ++k)
                {
                    const int at = (int) std::lround(k * hitSpacing);
                    const float before = at >= kWin ? s.getMagnitude(0, at - kWin, kWin) : 0.0f;
                    const float after  = s.getMagnitude(0, at, kWin);
                    if (after > 0.01f && after > 1.2f * before) ++found;
                }
                return found;
            };
            const auto ref = renderTrack0(setup, bpm, 64, kTotal);
            expectEquals(countOnsets(ref), kHits, "block 64: every hit sounds");
            for (int blk : { 512, 2048 })
            {
                const auto got = renderTrack0(setup, bpm, blk, kTotal);
                expectEquals(countOnsets(got), kHits, "block " + juce::String(blk) + ": every hit sounds");
                const float diff = largestDifference(got, ref, kTotal);
                logMessage("Kick 1/64, block " + juce::String(blk) + ": largest difference from block 64 " + juce::String(diff, 8));
                expect(diff < 1.0e-4f, "block " + juce::String(blk) + " plays the stream block 64 plays (difference " + juce::String(diff, 6) + ")");
            }
        }

        // A Hat retrigger cuts the ringing hit at the new hit's own sample: the old one plays right up to it, with no silence
        // from the block's start to the onset.
        beginTest("open hats on every 1/16 at block 2048: no run of silence before any onset");
        {
            constexpr int kBlk = 2048, kTotal = 48 * kBlk;   // two bars at 120 BPM: 1/16 = 6000 samples, so onsets land mid-block
            auto setup = [](PluginProcessor& p)
            {
                setParam(p.apvts, layerParamId(0, "eng"), (float) toIndex(EngineType::Hat));
                setParam(p.apvts, layerParamId(0, "swing"), 0.0f);
                auto& row = p.getTrack(0).row;
                for (int s = 0; s < StepRow::kNumSteps; ++s) { row.setOn(s, true); row.setOpen(s, true); }
            };
            const auto s = renderTrack0(setup, 120.0, kBlk, kTotal);
            int worstRun = 0, quietBefore = 0;
            for (int k = 1; k * 6000 < kTotal; ++k)
            {
                // The longest run of exact zeros in the 512 samples before onset k, and whether the old hit is still heard there.
                const int at = k * 6000;
                int run = 0;
                for (int i = at - 512; i < at; ++i)
                {
                    run = s.getSample(0, i) == 0.0f ? run + 1 : 0;
                    worstRun = juce::jmax(worstRun, run);
                }
                if (s.getMagnitude(0, at - 64, 64) < 1.0e-3f) ++quietBefore;
            }
            logMessage("open hats at block 2048: longest zero run before an onset " + juce::String(worstRun));
            expect(worstRun < 4, "a run of " + juce::String(worstRun) + " zero samples before an onset");
            expectEquals(quietBefore, 0, "the ringing open hat is heard right up to every new hit");
        }

        // A new chord over a sounding one fades the old voice out under the new attack; a hard reset jumps by the old level.
        beginTest("Chord retrigger on default settings: the sample-to-sample step at each onset is no larger than in the body");
        {
            constexpr int kBlk = 512, kTotal = 192 * kBlk;   // 1/16 every 6000 samples at 120 BPM, each chord still sounding at the next
            auto setup = [](PluginProcessor& p)
            {
                setParam(p.apvts, layerParamId(0, "eng"), (float) toIndex(EngineType::Chord));
                setParam(p.apvts, layerParamId(0, "swing"), 0.0f);
                auto& row = p.getTrack(0).row;
                for (int s = 0; s < StepRow::kNumSteps; ++s) row.setOn(s, true);
            };
            const auto s = renderTrack0(setup, 120.0, kBlk, kTotal);
            // The largest |x[i] - x[i-1]| on the left side over [from, to).
            auto peakStep = [&](int from, int to)
            {
                float m = 0.0f;
                for (int i = juce::jmax(1, from); i < to; ++i) m = juce::jmax(m, std::abs(s.getSample(0, i) - s.getSample(0, i - 1)));
                return m;
            };
            float worstRatio = 0.0f;
            for (int k = 1; k * 6000 + 96 < kTotal; ++k)
            {
                const int at = k * 6000;
                const float onset = peakStep(at - 8, at + 96);    // across the retrigger
                const float body  = peakStep(at - 1200, at - 200);   // the sounding chord just before it
                expect(body > 1.0e-3f, "the chord is sounding before onset " + juce::String(k));
                worstRatio = juce::jmax(worstRatio, onset / juce::jmax(1.0e-6f, body));
            }
            logMessage("Chord retrigger: worst onset step / body step " + juce::String(worstRatio, 3));
            expect(worstRatio < 1.5f, "a retrigger steps " + juce::String(worstRatio, 2) + "x the body's largest step (a click)");
        }

        // The feedback round trip is a whole number of 1/16 notes, so the echo it makes falls at the same time at any block size.
        beginTest("RumbleEngine: an impulse with Feedback 0.5 echoes at the same times at blocks of 128 and 2048");
        {
            constexpr int kTotal = 16 * 2048;   // 120 BPM: the tap at 1/16 = 6000, the first fed-back echo at 12000
            auto impulseResponse = [&](int blk)
            {
                RumbleEngine r;
                r.prepare(sr, blk);
                juce::AudioBuffer<float> all(2, kTotal), in(2, blk), out(2, blk);
                all.clear();
                // One impulse in the first block, then silence; dry, one tap at 1/16, no reverb, open filters.
                for (int pos = 0; pos < kTotal; pos += blk)
                {
                    r.setParams(120.0, 0.0f, 1.0f, 0.0f, 0.0f, 0.5f, 0.0f, 18000.0f, 20000.0f, 0.0f, 20000.0f, 0.5f);
                    in.clear();
                    if (pos == 0) { in.setSample(0, 0, 1.0f); in.setSample(1, 0, 1.0f); }
                    out.clear();
                    r.render(in, out, blk);
                    for (int c = 0; c < 2; ++c) all.copyFrom(c, pos, out, c, 0, blk);
                }
                return all;
            };
            // Where the loudest sample of [from, to) lies.
            auto peakAt = [](const juce::AudioBuffer<float>& b, int from, int to)
            {
                int best = from;
                for (int i = from; i < to; ++i) if (std::abs(b.getSample(0, i)) > std::abs(b.getSample(0, best))) best = i;
                return best;
            };
            const auto small = impulseResponse(128), large = impulseResponse(2048);
            const int echoSmall = peakAt(small, 7000, 15000), echoLarge = peakAt(large, 7000, 15000);
            logMessage("Rumble second echo at " + juce::String(echoSmall) + " (block 128) and " + juce::String(echoLarge) + " (block 2048)");
            expectEquals(echoSmall, echoLarge, "the second echo falls at the same sample");
            expect(std::abs(echoSmall - 12000) <= 4, "a 1/16 tap plus a 1/16 feedback round trip: about 12000 samples, not " + juce::String(echoSmall));
            expect(std::abs(small.getSample(0, echoSmall)) > 0.05f, "and the echo is audible");
            const float diff = largestDifference(small, large, kTotal);
            logMessage("Rumble impulse: largest difference between blocks 128 and 2048 " + juce::String(diff, 8));
            expect(diff < 1.0e-5f, "the whole response is the same at both block sizes (difference " + juce::String(diff, 6) + ")");
        }

        // reset() silences the delay line without wiping it (too large for the audio thread): the taps stop reading behind
        // the write head and only the pending feedback is cleared. After a feed longer than the whole line, a reset engine
        // must answer an impulse with no echo of the old feed.
        beginTest("RumbleEngine: after a feed longer than the delay line, reset leaves no stale echo (48 kHz and 192 kHz)");
        {
            constexpr int kBlk = 512;
            for (const double rate : { 48000.0, 192000.0 })
            {
                const juce::String at = juce::String((int) rate) + " Hz";
                // Drive, three taps and Feedback 0.5; `revMix` the reverb's share.
                auto params = [](RumbleEngine& r, float revMix) { r.setParams(120.0, 0.3f, 1.0f, 0.7f, 0.5f, 0.5f, revMix, 8000.0f, 18000.0f, 0.2f, 20000.0f, 0.5f); };
                // Prepare, feed a 60 Hz tone at `level` for 3.5 s (the line holds 3 s), then optionally reset.
                auto fed = [&](RumbleEngine& r, float revMix, float level, bool doReset)
                {
                    r.prepare(rate, kBlk);
                    juce::AudioBuffer<float> in(2, kBlk), out(2, kBlk);
                    juce::int64 t = 0;
                    for (int b = 0; b < (int) (3.5 * rate / kBlk); ++b)
                    {
                        params(r, revMix);
                        for (int i = 0; i < kBlk; ++i, ++t)
                            for (int c = 0; c < 2; ++c) in.setSample(c, i, level * std::sin(juce::MathConstants<float>::twoPi * 60.0f * (float) t / (float) rate));
                        out.clear();
                        r.render(in, out, kBlk);
                    }
                    if (doReset) r.reset();
                };
                // Four silent blocks, an impulse, then 1.5 s: past the taps and several feedback round trips.
                const int total = 4 * kBlk + (int) (1.5 * rate) / kBlk * kBlk;
                auto answer = [&](RumbleEngine& r, float revMix)
                {
                    juce::AudioBuffer<float> all(2, total), in(2, kBlk), out(2, kBlk);
                    for (int pos = 0; pos < total; pos += kBlk)
                    {
                        params(r, revMix);
                        in.clear();
                        if (pos == 4 * kBlk) { in.setSample(0, 0, 1.0f); in.setSample(1, 0, 1.0f); }
                        out.clear();
                        r.render(in, out, kBlk);
                        for (int c = 0; c < 2; ++c) all.copyFrom(c, pos, out, c, 0, kBlk);
                    }
                    return all;
                };

                // Without reverb: the reset engine answers exactly as a freshly prepared one; without the reset the feed is heard.
                {
                    RumbleEngine fresh, reset, kept;
                    fresh.prepare(rate, kBlk);
                    fed(reset, 0.0f, 0.8f, true);
                    fed(kept, 0.0f, 0.8f, false);
                    const auto ref = answer(fresh, 0.0f);
                    const float diff = largestDifference(answer(reset, 0.0f), ref, total), control = largestDifference(answer(kept, 0.0f), ref, total);
                    logMessage("Rumble reset, no reverb, " + at + ": difference from a fresh engine " + juce::String(diff, 8) + " (without the reset " + juce::String(control, 4) + ")");
                    expect(ref.getMagnitude(0, total) > 0.05f, "the impulse sounds, " + at);
                    expect(control > 0.01f, "control: without the reset the old feed is still heard, " + at);
                    expect(diff < 1.0e-6f, "after reset the engine answers as a fresh one, " + at + " (difference " + juce::String(diff, 8) + ")");
                }

                // With reverb: an engine reset after a loud feed answers exactly as one reset after the same time on silence, so
                // nothing of the feed's audio is left. (The reverb's reset is not bit-identical to a fresh prepare at 192 kHz:
                // a reset after silence differs from a fresh engine too, so that difference holds no audio.)
                {
                    RumbleEngine loud, quiet;
                    fed(loud, 0.3f, 0.8f, true);
                    fed(quiet, 0.3f, 0.0f, true);
                    const float diff = largestDifference(answer(loud, 0.3f), answer(quiet, 0.3f), total);
                    logMessage("Rumble reset, reverb 0.3, " + at + ": loud feed against silent feed " + juce::String(diff, 8));
                    expect(diff < 1.0e-6f, "with reverb, a reset after a loud feed equals one after silence, " + at + " (difference " + juce::String(diff, 8) + ")");
                }
            }
        }
    }
};

static TrackRenderTest trackRenderTest;
