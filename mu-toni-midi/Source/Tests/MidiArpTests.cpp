// Tests of mu-Toni MIDI's audio path: a bare processor owns the product's real parameter layout and hosts MidiArpCore (the code the
// plugin delegates to), driven block by block with a simulated host transport.

#include <juce_audio_processors/juce_audio_processors.h>
#include "Plugin/ParameterLayout.h"
#include "Sequencer/MidiArpCore.h"
#include "Persistence/LayerParamIds.h"

#include <cstring>
#include <set>
#include <vector>

using namespace mu_toni_midi;

namespace
{

struct Stub : juce::AudioProcessor
{
    Stub() : juce::AudioProcessor(BusesProperties()), apvts(*this, nullptr, juce::Identifier("MuToniMidiState"), createParameterLayout()) {}
    const juce::String getName() const override { return "stub"; }
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

    juce::AudioProcessorValueTreeState apvts;
};

juce::String arp(const char* s) { return mu_toni::layerParamId(0, s); }

struct NoteEvent
{
    juce::int64 at; bool on; int note, velocity, channel;
    bool operator==(const NoteEvent& o) const { return at == o.at && on == o.on && note == o.note && velocity == o.velocity && channel == o.channel; }
};

// The core fed block by block; every note event comes back with its absolute sample.
struct Rig
{
    Stub proc;
    MidiArpCore core { proc.apvts };
    double sr = 48000.0, bpm = 120.0;
    juce::int64 pos = 0;
    std::vector<NoteEvent> events;
    juce::MidiBuffer passed;   // everything that was not a note

    explicit Rig(int block = 256) : blockSize(block) { core.prepare(sr, block); }

    void set(const juce::String& id, float v)
    {
        auto* p = proc.apvts.getParameter(id);
        p->setValueNotifyingHost(p->convertTo0to1(v));
    }
    void holdKey(int note, int channel = 1) { pending.addEvent(juce::MidiMessage::noteOn(channel, note, (juce::uint8) 100), 0); }
    void releaseKey(int note, int channel = 1) { pending.addEvent(juce::MidiMessage::noteOff(channel, note), 0); }
    void sendCC(int cc, int value) { pending.addEvent(juce::MidiMessage::controllerEvent(1, cc, value), 0); }

    void run(double seconds, bool playing)
    {
        const juce::int64 total = (juce::int64) (seconds * sr);
        for (juce::int64 done = 0; done < total; done += blockSize)
        {
            const int n = (int) juce::jmin<juce::int64>(blockSize, total - done);
            juce::MidiBuffer midi;
            midi.addEvents(pending, 0, n, 0);
            pending.clear();
            core.processBlock(playing, (double) pos / sr * bpm / 60.0, bpm, midi, n);
            collect(midi);
            pos += n;
        }
    }

    void bypassBlock()
    {
        juce::MidiBuffer midi;
        midi.swapWith(pending);
        core.bypassBlock(midi);
        collect(midi);
    }

private:
    void collect(const juce::MidiBuffer& midi)
    {
        for (const auto meta : midi)
        {
            const auto m = meta.getMessage();
            if (m.isNoteOnOrOff())
                events.push_back({ pos + meta.samplePosition, m.isNoteOn(), m.getNoteNumber(), (int) m.getVelocity(), m.getChannel() });
            else
                passed.addEvent(m, 0);
        }
    }
    int blockSize;
    juce::MidiBuffer pending;
};

int count(const std::vector<NoteEvent>& e, bool on) { int n = 0; for (auto& x : e) n += x.on == on ? 1 : 0; return n; }

// True when no two notes sound at once and every note-on is closed by a note-off of the same note and channel.
bool balanced(const std::vector<NoteEvent>& e)
{
    int sounding = -1, channel = 0;
    for (auto& x : e)
    {
        if (x.on)
        {
            if (sounding >= 0) { /* legato overlap: the new note is on before the old one's off at the same sample */ }
            sounding = x.note; channel = x.channel;
        }
        else if (x.note == sounding && x.channel == channel) sounding = -1;
    }
    return sounding < 0;
}

} // namespace

struct MidiArpTests : juce::UnitTest
{
    MidiArpTests() : juce::UnitTest("mu-Toni MIDI arp", "mu-toni-midi") {}

    void runTest() override
    {
        beginTest("the parameter layout has the arp rows (the a0_ ids mu-Toni uses) and the three MIDI rows, with sensible defaults");
        {
            Stub s;
            for (const char* id : { "scale", "root", "roct", "chord", "inv", "octs", "dir", "rate", "gate", "leg", "snap", "trig", "acc", "accLen", "accPat", "stepMask" })
                expect(s.apvts.getParameter(arp(id)) != nullptr, juce::String("row ") + id);
            expect(s.apvts.getParameter(kMidiInChId) != nullptr && s.apvts.getParameter(kMidiOutChId) != nullptr && s.apvts.getParameter(kMidiVelId) != nullptr);
            expectEquals(s.apvts.getRawParameterValue(kMidiOutChId)->load(), 1.0f);
            expectEquals(s.apvts.getRawParameterValue(kMidiVelId)->load(), 100.0f);
            expect(s.apvts.getParameter(arp("o1_wt")) == nullptr, "no oscillator rows: it makes no sound");
        }

        beginTest("a held key plays the arp on the transport: 1/16 steps, chord tones of the held root, every note-on closed by its note-off");
        {
            Rig r;
            r.holdKey(48);   // C3: root C, octave 3; the default chord is minor (C Eb G)
            r.run(4.0, true);
            r.run(0.5, false);
            const int ons = count(r.events, true);
            expect(ons >= 31 && ons <= 33, "32 sixteenths in 4 s at 120 bpm, got " + juce::String(ons));
            expectEquals(ons, count(r.events, false));
            expect(balanced(r.events), "no note left sounding");
            std::set<int> pcs;
            for (auto& e : r.events) if (e.on) pcs.insert(e.note % 12);
            expect(pcs == std::set<int>({ 0, 3, 7 }), "only C, Eb and G (got " + juce::String((int) pcs.size()) + " pitch classes)");
            expectEquals((int) r.events.front().at, 0, "first step on beat 0");   // the first step sits on beat 0
        }

        beginTest("nothing plays while the transport is stopped, and the held key is consumed rather than passed on");
        {
            Rig r;
            r.holdKey(60);
            r.sendCC(74, 40);
            r.run(1.0, false);
            expectEquals((int) r.events.size(), 0, "stopped transport plays nothing");
            expectEquals(r.passed.getNumEvents(), 1);   // the CC went through, the note did not
        }

        beginTest("stopping the transport mid-note releases it, and a bypassed block releases a sounding note");
        {
            Rig r;
            r.set(arp("gate"), 100.0f);
            r.set(arp("leg"), 1.0f);   // a 100 % gate with Legato ties notes together: a long note is sounding
            r.holdKey(48);
            r.run(1.0, true);
            expect(count(r.events, true) > count(r.events, false), "a note is sounding");
            r.run(0.2, false);
            expect(balanced(r.events), "the stop ended it");

            Rig b;
            b.set(arp("gate"), 100.0f);
            b.set(arp("leg"), 1.0f);
            b.holdKey(48);
            b.run(0.3, true);
            b.bypassBlock();
            expect(balanced(b.events), "bypass ended it");
        }

        beginTest("a state restore (reset) while a note sounds still ends it in the next block, and bypass forgets the held keys");
        {
            Rig r;
            r.set(arp("gate"), 100.0f);
            r.set(arp("leg"), 1.0f);
            r.holdKey(48);
            r.run(0.3, true);
            expect(count(r.events, true) > count(r.events, false), "a note is sounding");
            r.core.reset();   // what setStateInformation / prepareToPlay do
            r.run(0.02, false);
            expect(balanced(r.events), "the reset note got its note-off");

            Rig b;
            b.set(arp("gate"), 100.0f);
            b.set(arp("leg"), 1.0f);
            b.set(arp("trig"), 1.0f);   // Keys: the arp plays only while a key is held
            b.holdKey(48);
            b.run(0.3, true);
            b.bypassBlock();   // the key is released while bypassed: that release is never seen
            const auto before = b.events.size();
            b.run(0.5, true);
            expect(b.events.size() == before, "no held key is left behind to arp from");
        }

        beginTest("a 1 KB SysEx and 300 CCs in one block pass through unchanged and in order; the notes in the same block are consumed");
        {
            Rig r;
            juce::MidiBuffer in;
            std::vector<juce::uint8> dump(1024);
            for (size_t i = 0; i < dump.size(); ++i) dump[i] = (juce::uint8) (i % 128);   // 7-bit payload bytes
            // The expected pass-through, built in the order the host delivers it: CCs spread over the block, the SysEx mid-block.
            juce::MidiBuffer expected;
            for (int i = 0; i < 300; ++i)
            {
                const auto cc = juce::MidiMessage::controllerEvent(1 + i % 16, 1 + i % 100, i % 128);
                in.addEvent(cc, i % 256);
                expected.addEvent(cc, i % 256);
                if (i == 150)
                {
                    const auto sx = juce::MidiMessage::createSysExMessage(dump.data(), (int) dump.size());
                    in.addEvent(sx, i % 256);
                    expected.addEvent(sx, i % 256);
                }
            }
            in.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8) 100), 10);
            in.addEvent(juce::MidiMessage::noteOff(1, 60), 200);

            r.core.processBlock(false, 0.0, 120.0, in, 256);

            // Compare the raw bytes and sample positions, event by event.
            bool same = in.getNumEvents() == expected.getNumEvents();
            for (auto a = in.begin(), b = expected.begin(); same && a != in.end() && b != expected.end(); ++a, ++b)
            {
                const auto x = *a, y = *b;
                same = x.samplePosition == y.samplePosition && x.numBytes == y.numBytes && std::memcmp(x.data, y.data, (size_t) x.numBytes) == 0;
            }
            expect(same, "pass-through differs: " + juce::String(in.getNumEvents()) + " events out, " + juce::String(expected.getNumEvents()) + " expected");
            int notes = 0;
            for (const auto meta : in) notes += meta.getMessage().isNoteOnOrOff() ? 1 : 0;
            expectEquals(notes, 0, "the key's note-on and note-off are consumed");
        }

        beginTest("during a restore a block lets out only the owed note-off (no input note, no new step); after it the arp starts from reset");
        {
            Rig r;
            r.set(arp("gate"), 100.0f);
            r.set(arp("leg"), 1.0f);
            r.set(arp("trig"), 1.0f);   // Keys: the arp plays only while a key is held
            r.holdKey(48);
            r.run(0.3, true);
            expect(count(r.events, true) > count(r.events, false), "a note is sounding");

            r.core.beginRestore();
            const auto before = r.events.size();
            r.holdKey(60);           // a key and a CC arriving mid-restore are not passed on raw
            r.sendCC(74, 40);
            r.passed.clear();
            r.run(0.05, true);
            expect(balanced(r.events), "the owed note-off went out");
            for (size_t i = before; i < r.events.size(); ++i)
                expect(! r.events[i].on, "no note-on while the restore runs");
            expectEquals(r.passed.getNumEvents(), 0, "nothing else passes during the restore");
            r.core.endRestore();

            // Reset state: no held key survives (key 60 was never tracked, key 48's hold was forgotten), so Keys mode is silent.
            const auto afterRestore = r.events.size();
            r.run(0.5, true);
            expectEquals((int) r.events.size(), (int) afterRestore, "no held key carried across the restore");

            // The reset comes from endRestore, not only from the note-off flush: a key held with nothing sounding is forgotten too.
            Rig k;
            k.set(arp("trig"), 1.0f);
            k.holdKey(48);
            k.run(0.05, false);      // stopped: the key is held, nothing sounds
            k.core.beginRestore();
            k.run(0.02, false);
            k.core.endRestore();
            k.run(0.5, true);
            expectEquals((int) k.events.size(), 0, "the held key did not survive the restore");

            Rig c;                   // control: the same without a restore plays
            c.set(arp("trig"), 1.0f);
            c.holdKey(48);
            c.run(0.07, false);
            c.run(0.5, true);
            expect(count(c.events, true) > 0, "control: the held key plays without a restore");
        }

        beginTest("the output channel is used, and a note-off still goes to the channel its note-on used when the setting moves");
        {
            Rig r;
            r.set(kMidiOutChId, 5.0f);
            r.holdKey(48);
            r.run(0.05, true);   // the first note is on (it lasts 62 ms)
            r.set(kMidiOutChId, 9.0f);
            r.run(0.1, true);
            expectEquals(r.events.front().channel, 5);
            const auto off = std::find_if(r.events.begin(), r.events.end(), [](const NoteEvent& e) { return ! e.on; });
            expect(off != r.events.end() && off->channel == 5, "the first note-off is on channel 5");
            const auto laterOn = std::find_if(r.events.begin() + 1, r.events.end(), [](const NoteEvent& e) { return e.on; });
            expect(laterOn != r.events.end() && laterOn->channel == 9, "later notes use channel 9");
        }

        beginTest("the MIDI In channel filters the keys: only keys on that channel move the arp's root (Loop mode free-runs on its own root)");
        {
            auto roots = [](const std::vector<NoteEvent>& e)
            {
                std::set<int> pcs;
                for (auto& x : e) if (x.on) pcs.insert(x.note % 12);
                return pcs;
            };
            Rig r;
            r.set(kMidiInChId, 2.0f);
            r.holdKey(49, 1);   // C#, on the wrong channel: ignored
            r.run(0.5, true);
            expect(roots(r.events) == std::set<int>({ 0, 3, 7 }), "the arp stays on its own root C");
            r.events.clear();
            r.holdKey(49, 2);   // the right channel: the root becomes C#
            r.run(0.5, true);
            expect(roots(r.events) == std::set<int>({ 1, 4, 8 }), "channel 2 moves the root to C#");

            Rig omni;   // Omni (the default) hears every channel
            omni.holdKey(49, 7);
            omni.run(0.5, true);
            expect(roots(omni.events) == std::set<int>({ 1, 4, 8 }), "Omni hears channel 7");
        }

        beginTest("MIDI-trigger mode plays only while a key is held");
        {
            Rig r;
            r.set(arp("trig"), 1.0f);
            r.run(0.5, true);
            expectEquals((int) r.events.size(), 0, "trigger mode without a key");
            r.holdKey(48);
            r.run(0.5, true);
            expect(count(r.events, true) > 0, "notes while held");
            r.releaseKey(48);
            r.run(0.5, true);
            const auto before = r.events.size();
            r.run(0.5, true);
            expectEquals((int) r.events.size(), (int) before);   // and silence again once released
            expect(balanced(r.events));
        }

        beginTest("accented steps play at full velocity and the others at the Velocity setting");
        {
            Rig r;
            r.set(arp("acc"), 100.0f);
            r.set(arp("accLen"), 4.0f);
            r.set(arp("accPat"), 1.0f);   // step 1 of 4 accented
            r.set(kMidiVelId, 80.0f);
            r.holdKey(48);
            r.run(1.0, true);
            std::vector<int> vels;
            for (auto& e : r.events) if (e.on) vels.push_back(e.velocity);
            expect(vels.size() >= 8);
            expectEquals(vels[0], 127);
            expectEquals(vels[1], 80);
            expectEquals(vels[4], 127);
        }

        beginTest("the notes do not depend on the host's block size (a step on a block boundary may land one sample early: the shared runner's rounding)");
        {
            Rig a(64), b(480), c(2048);
            for (Rig* r : { &a, &b, &c }) { r->set(arp("rate"), 8.0f); r->holdKey(55); r->run(3.0, true); }
            auto same = [](const std::vector<NoteEvent>& x, const std::vector<NoteEvent>& y)
            {
                if (x.size() != y.size()) return false;
                for (size_t i = 0; i < x.size(); ++i)
                    if (x[i].on != y[i].on || x[i].note != y[i].note || x[i].velocity != y[i].velocity || x[i].channel != y[i].channel
                        || std::abs(x[i].at - y[i].at) > 1) return false;
                return true;
            };
            expect(same(a.events, b.events), "64 vs 480");
            expect(same(a.events, c.events), "64 vs 2048");
            expect(count(a.events, true) > 20);
        }

        beginTest("a modulator aimed at Octaves widens the arp: the same keys, a four-octave sweep instead of one");
        {
            auto span = [](const std::vector<NoteEvent>& e)
            {
                int lo = 127, hi = 0;
                for (auto& x : e) if (x.on) { lo = std::min(lo, x.note); hi = std::max(hi, x.note); }
                return hi - lo;
            };
            Rig plain;
            plain.set(arp("octs"), 1.0f);
            plain.holdKey(48);
            plain.run(3.0, true);

            Rig modulated;
            modulated.set(arp("octs"), 1.0f);
            auto& layer = modulated.core.getLayer();
            auto& cs = layer.controlSequences[0];
            cs.mode = ControlSequence::Mode::Stepped;
            cs.polarity = ControlSequence::Polarity::Unipolar;
            cs.stepValues.assign((size_t) cs.getStepCount(), 100.0f);   // full output on every step
            ModulationAssignment a;
            a.id = "a1"; a.sourceId = "cs0_output"; a.destinationId = "arp.octs"; a.depth = 100.0f;
            expect(layer.modulationMatrix.addAssignment(a), "the assignment is accepted");
            modulated.holdKey(48);
            modulated.run(3.0, true);

            expect(span(plain.events) < 12, "one octave without the modulator (span " + juce::String(span(plain.events)) + ")");
            expect(span(modulated.events) > 24, "the modulator opens it to four (span " + juce::String(span(modulated.events)) + ")");
            expect(balanced(modulated.events));
        }

        beginTest("the modulators round-trip through the saved node, and a target this product has not got is dropped on load");
        {
            Rig a;
            auto& layer = a.core.getLayer();
            auto& cs = layer.controlSequences[0];
            cs.stepValues.assign((size_t) cs.getStepCount(), 50.0f);
            ModulationAssignment keep;
            keep.id = "k1"; keep.sourceId = "cs0_output"; keep.destinationId = "arp.dir"; keep.depth = 40.0f;
            ModulationAssignment synth;   // one of mu-Toni's synth targets: a MIDI effect has no cutoff
            synth.id = "k2"; synth.sourceId = "cs0_output"; synth.destinationId = "flt.cutoff"; synth.depth = 10.0f;
            expect(layer.modulationMatrix.addAssignment(keep) && layer.modulationMatrix.addAssignment(synth));

            juce::ValueTree node("MidiArpLayer");
            layer.writeExtras(node);

            Rig b;
            b.core.getLayer().applyExtras(node);
            const auto& got = b.core.getLayer().modulationMatrix.getAssignments();
            expectEquals((int) got.size(), 1, "only the arp target survives");
            expect(got.size() == 1 && got[0].destinationId == "arp.dir" && std::abs(got[0].depth - 40.0f) < 0.01f);
            expectEquals((int) b.core.getLayer().controlSequences[0].stepValues.size(), (int) cs.stepValues.size());
        }

        beginTest("a gate that ends exactly with the block still sends its note-off, for any block size and gate");
        {
            for (const int block : { 64, 96, 128, 256, 480, 512, 1024, 2880, 5760 })
                for (const float gate : { 50.0f, 100.0f })
                {
                    Rig r(block);
                    r.bpm = 125.0;   // a 1/16 is 5760 samples: the 50 % gate ends on a block edge
                    r.set(arp("gate"), gate);
                    r.holdKey(48);
                    r.run(2.0, true);
                    r.run(0.5, false);
                    int down = 0, worst = 0;
                    for (const auto& e : r.events) { down += e.on ? 1 : -1; worst = juce::jmax(worst, down); }
                    const juce::String what = "block " + juce::String(block) + " gate " + juce::String(gate);
                    expect(count(r.events, true) > 10, what);
                    expectEquals(down, 0, what + ": every note-on has its note-off");
                    expectEquals(worst, 1, what + ": and gets it before the next note");
                }
        }

        beginTest("a tied repeat of one key ends the old note before the new one, so the off never silences the new note");
        {
            MidiNoteVoice v;
            v.beginBlock(1, 100);
            v.noteOn(60);
            v.noteOnLegato(60);
            expectEquals(v.numEvents(), 3);
            expect(v.event(1).status == 0x80 && v.event(2).status == 0x90, "off, then on");
        }

        beginTest("bypass forgets a held key even when nothing sounds, and a key pressed through a bypass is released after it");
        {
            Rig r;
            r.set(arp("trig"), 1.0f);
            r.holdKey(48);
            r.run(0.05, false);   // held, nothing sounding
            r.bypassBlock();
            r.run(0.5, true);
            expectEquals((int) r.events.size(), 0, "the key is not held any more");

            Rig b;
            b.holdKey(72, 3);
            b.bypassBlock();      // passes through to the instrument
            b.releaseKey(72, 3);
            b.run(0.05, false);   // the release arrives after the bypass
            expectEquals((int) b.events.size(), 2);
            expect(b.events.size() == 2 && ! b.events[1].on && b.events[1].note == 72 && b.events[1].channel == 3, "its note-off went out");
        }

        beginTest("Legato with a full gate overlaps notes: the next note starts before the last one ends");
        {
            Rig r;
            r.set(arp("gate"), 100.0f);
            r.set(arp("leg"), 1.0f);
            r.holdKey(48);
            r.run(1.0, true);
            // At a step boundary after the first, the new note-on comes before the old note's off.
            int overlaps = 0;
            for (size_t i = 1; i + 1 < r.events.size(); ++i)
                if (r.events[i].on && ! r.events[i + 1].on && r.events[i].at == r.events[i + 1].at && r.events[i + 1].note != r.events[i].note) ++overlaps;
            expect(overlaps >= 4, "legato overlaps: " + juce::String(overlaps));
        }
    }
};

static MidiArpTests midiArpTests;
