#include "MidiOutputEngine.h"

void MidiOutputEngine::prepare(double sr, int)
{
    sampleRate           = sr;
    noteDurationSamples  = (int)(sr * 0.020);
}

void MidiOutputEngine::trigger(juce::MidiBuffer& midiOut, int sampleOffset,
                                int midiNote, int midiChannel, float velocity)
{
    if (activeNote >= 0)
    {
        // The owed note-off goes out when it was due (the countdown is relative to this block's start), at the latest
        // with the new note-on, so a second hit later in the same block does not stretch the first note.
        const int offAt = noteOffCountdown >= 0 ? juce::jlimit(0, sampleOffset, noteOffCountdown) : sampleOffset;
        midiOut.addEvent(juce::MidiMessage::noteOff(activeChannel, activeNote), offAt);
        activeNote = -1;
    }

    const auto vel = (juce::uint8)juce::jlimit(0, 127, (int)(velocity * 127.0f));
    midiOut.addEvent(juce::MidiMessage::noteOn(midiChannel, midiNote, vel), sampleOffset);
    activeNote       = midiNote;
    activeChannel    = midiChannel;
    noteOffCountdown = noteDurationSamples + sampleOffset;   // counted from block start, so the off never precedes this on
}

void MidiOutputEngine::processBlock(juce::MidiBuffer& midiOut, int blockSize)
{
    if (activeNote < 0 || noteOffCountdown < 0) return;

    noteOffCountdown -= blockSize;
    if (noteOffCountdown < 0)   // exactly 0 is the next block's first sample: this block's end is outside its buffer
    {
        const int offset = juce::jmax(0, blockSize + noteOffCountdown);
        midiOut.addEvent(juce::MidiMessage::noteOff(activeChannel, activeNote), offset);
        activeNote       = -1;
        noteOffCountdown = -1;
    }
}
