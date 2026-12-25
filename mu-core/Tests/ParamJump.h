#pragma once

#include "Tests/ClickMeter.h"
#include "Plugin/ProcessorBase.h"

#include <functional>

// Every parameter of a layer in turn jumps to its other end and back while one held, dark note plays: what a preset load does to
// a sounding layer, one setting at a time. A jump is a click when the first 40 ms after it hold more above 2 kHz than the
// settled sound does.
namespace mu_click
{
struct Jump { juce::String id; double worst, settled; };

inline std::vector<Jump> jumpEveryParam(ProcessorBase& p, const juce::String& prefix, double sampleRate, int blockSize,
                                        const std::function<void(int frames)>& moveHost, const juce::StringArray& skip)
{
    juce::AudioBuffer<float> b(juce::jmax(2, p.getTotalNumOutputChannels()), blockSize);
    auto play = [&](int blocks)
    {
        std::vector<float> out;
        for (int k = 0; k < blocks; ++k)
        {
            juce::MidiBuffer midi;
            b.clear();
            p.processBlock(b, midi);
            moveHost(blockSize);
            out.insert(out.end(), b.getReadPointer(0), b.getReadPointer(0) + blockSize);
        }
        return out;
    };
    std::vector<Jump> jumps;
    const int settle = juce::roundToInt(0.06 * sampleRate / blockSize), quick = juce::roundToInt(0.04 * sampleRate / blockSize);
    for (auto* raw : p.getParameters())
    {
        auto* param = dynamic_cast<juce::RangedAudioParameter*>(raw);
        if (param == nullptr || ! param->getParameterID().startsWith(prefix)) continue;
        const auto name = param->getParameterID().substring(prefix.length());
        if (skip.contains(name)) continue;
        const float home = param->getValue();
        const float away = home < 0.5f ? 1.0f : 0.0f;
        Jump j { name, -200.0, -200.0 };
        for (const float to : { away, home })
        {
            auto s = play(settle);
            const auto from = s.size();
            param->setValueNotifyingHost(to);
            const auto after = play(quick + settle);
            s.insert(s.end(), after.begin(), after.end());
            // `s` up to the end of the 40 ms holds the jump; the rest is the settled sound.
            const auto split = from + (size_t) (quick * blockSize);
            const double worst = clickDb({ s.begin(), s.begin() + (long long) split }, sampleRate, from);
            const double settled = std::max(clickDb(s, sampleRate, split), clickDb({ s.begin(), s.begin() + (long long) from }, sampleRate, from / 2));
            if (worst - std::max(settled, -45.0) > j.worst - std::max(j.settled, -45.0)) { j.worst = worst; j.settled = settled; }
        }
        jumps.push_back(j);
    }
    std::sort(jumps.begin(), jumps.end(), [](const Jump& a, const Jump& c) { return a.worst - std::max(a.settled, -45.0) > c.worst - std::max(c.settled, -45.0); });
    return jumps;
}
} // namespace mu_click
