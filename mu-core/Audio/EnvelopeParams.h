#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <cmath>

// Updating a juce::ADSR's parameters while it runs. juce::ADSR::setParameters recomputes the release rate as
// sustain / (release x sampleRate) (juce_ADSR.h recalculateRates): with Sustain 0 that rate is 0 and a release
// in progress jumps straight to idle, and with Sustain above 0 a release started from another level changes
// length (noteOff took its rate from the current level). Voices that push their parameters every block must
// therefore apply them only when they changed and never while the envelope is releasing; the change lands
// once the release has ended or the next note starts.
namespace mu_env
{
inline bool sameParameters (const juce::ADSR::Parameters& a, const juce::ADSR::Parameters& b) noexcept
{
    return a.attack == b.attack && a.decay == b.decay && a.sustain == b.sustain && a.release == b.release;
}

// `releasing` is the caller's flag: set at noteOff, cleared at noteOn.
template <class Envelope>
inline void applyParameters (Envelope& env, const juce::ADSR::Parameters& p, bool releasing) noexcept
{
    if (releasing && env.isActive())
        return;
    if (! sameParameters (env.getParameters(), p))
        env.setParameters (p);
}

// juce::ADSR's envelope (the same shapes, sample for sample, for a note that starts from silence) without its clicks:
//   - a note over a sounding one attacks from the level the envelope is at, with its corners rounded (two one-pole
//     low-passes of 0.4 ms), as an analogue envelope does. A note from silence keeps its full, unrounded attack.
//   - a Sustain change glides (5 ms) instead of stepping.
//   - setSampleRate takes effect at once; juce::ADSR keeps the old rates until its parameters next change.
class Adsr
{
public:
    void setSampleRate (double newRate) noexcept
    {
        sampleRate = newRate > 0.0 ? newRate : 44100.0;
        roundCoeff = coeffFor (0.0004);
        glideCoeff = coeffFor (0.005);
        updateRates();
    }

    void setParameters (const juce::ADSR::Parameters& p) noexcept { params = p; updateRates(); }
    const juce::ADSR::Parameters& getParameters() const noexcept  { return params; }

    bool isActive() const noexcept { return state != State::idle || rounding; }

    // At zero until the next note: idle, or held at a Sustain of 0 after its decay.
    bool isSilent() const noexcept
    {
        if (! isActive()) return true;
        return state == State::sustain && params.sustain <= 0.0f && value <= 0.0f && (! rounding || smooth2 < 1.0e-5f);
    }

    void reset() noexcept
    {
        value = smooth1 = smooth2 = 0.0f;
        state = State::idle;
        rounding = arriving = false;
    }

    void noteOn() noexcept
    {
        if (isActive() && ! rounding)
        {
            smooth1 = smooth2 = value;
            rounding = true;
        }
        if (attackRate > 0.0f)     { state = State::attack; }
        else if (decayRate > 0.0f) { value = 1.0f; state = State::decay; arriving = rounding; }
        else                       { value = params.sustain; state = State::sustain; }
    }

    void noteOff() noexcept
    {
        if (state == State::idle) return;
        arriving = false;
        if (params.release > 0.0f)
        {
            releaseRate = (float) (value / (params.release * sampleRate));
            state = State::release;
        }
        else
        {
            value = 0.0f;
            state = State::idle;
        }
    }

    float getNextSample() noexcept
    {
        const float raw = advance();
        if (! rounding) return raw;

        smooth1 += roundCoeff * (raw - smooth1);
        smooth2 += roundCoeff * (smooth1 - smooth2);
        // The decay waits for the rounded level to arrive, or a very short sound would lose its peak.
        if (arriving && smooth2 >= 0.95f) arriving = false;
        if (state == State::idle && smooth2 < 1.0e-5f)
        {
            rounding = false;
            smooth1 = smooth2 = 0.0f;
        }
        return smooth2;
    }

    void applyEnvelopeToBuffer (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept
    {
        if (! isActive()) { buffer.clear (startSample, numSamples); return; }
        const int channels = buffer.getNumChannels();
        for (int i = startSample; i < startSample + numSamples; ++i)
        {
            const float gain = getNextSample();
            for (int c = 0; c < channels; ++c) buffer.getWritePointer (c)[i] *= gain;
        }
    }

private:
    enum class State { idle, attack, decay, sustain, release };

    float coeffFor (double seconds) const noexcept { return (float) (1.0 - std::exp (-1.0 / (seconds * sampleRate))); }

    float advance() noexcept
    {
        switch (state)
        {
            case State::idle:    return 0.0f;
            case State::attack:
                value += attackRate;
                if (value >= 1.0f) { value = 1.0f; state = decayRate > 0.0f ? State::decay : State::sustain; }
                break;
            case State::decay:
                if (arriving) break;
                value -= decayRate;
                if (value <= params.sustain)
                {
                    // Reached it, or it was moved above the level: there it glides up.
                    if (params.sustain - value <= decayRate) value = params.sustain;
                    state = State::sustain;
                }
                break;
            case State::sustain:
                if (value != params.sustain)
                {
                    value += glideCoeff * (params.sustain - value);
                    if (std::abs (value - params.sustain) < 1.0e-5f) value = params.sustain;
                }
                break;
            case State::release:
                value -= releaseRate;
                if (value <= 0.0f) { value = 0.0f; state = State::idle; }
                break;
        }
        return value;
    }

    // A release keeps the rate its noteOff took from the level it started at.
    void updateRates() noexcept
    {
        const auto rate = [this] (float distance, float seconds)
        {
            return seconds > 0.0f ? (float) (distance / (seconds * sampleRate)) : -1.0f;
        };
        attackRate = rate (1.0f, params.attack);
        decayRate  = rate (1.0f - params.sustain, params.decay);
        if (state == State::attack && attackRate <= 0.0f)     state = decayRate > 0.0f ? State::decay : State::sustain;
        else if (state == State::decay && decayRate <= 0.0f)  state = State::sustain;
    }

    State state = State::idle;
    juce::ADSR::Parameters params;
    double sampleRate = 44100.0;
    float value = 0.0f, attackRate = -1.0f, decayRate = -1.0f, releaseRate = 0.0f;
    float smooth1 = 0.0f, smooth2 = 0.0f, roundCoeff = 1.0f, glideCoeff = 1.0f;
    bool rounding = false, arriving = false;
};
} // namespace mu_env
