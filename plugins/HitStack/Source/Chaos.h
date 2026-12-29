#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>

// Chance without chance: a sound that seems to pick from several samples at random, but always the same way. A hit is one
// of eight variants. Each variant is a fixed pair of values for the sources Chaos 1 and Chaos 2, so there are eight finished
// sounds to work on. Which one plays is written in a sequence that belongs to places in the song, open to be edited.
namespace hs
{
    struct Chaos
    {
        static constexpr int variants = 8, sources = 2, pageSteps = 32, maxPages = 16, maxSteps = pageSteps * maxPages;

        std::array<std::array<float, sources>, variants> values {};   // -1..1: either side of the knob
        std::array<juce::uint8, maxSteps> steps {};                   // which variant, 0..7
        int pages = 4, rate = 2;

        struct Rate { const char* name; double beats; };   // quarter notes
        static const std::array<Rate, 5>& rates();
        double stepBeats() const { return rates()[(size_t) rate].beats; }
        int length() const { return pages * pageSteps; }

        void newValues (juce::Random&);     // spread evenly, so no two variants are nearly the same
        void newSteps (juce::Random&);      // never the same twice in a row; what hasn't been used for a while is more likely
        static Chaos random (juce::Random&);
        bool operator== (const Chaos&) const = default;
    };

    // Reads the sequence, on the audio thread. The place in the song says which bar it is. More hits within one bar take
    // the following bars, one each, and a variant that has just played is passed over, so nothing comes twice in a row.
    class ChaosPlayer
    {
    public:
        ChaosPlayer();
        void set (const Chaos&);            // message thread

        // The variant for a hit at `beat` quarter notes, or for the next one in order when the song stands still.
        // `time` is a running sample count: hits less than 20 ms apart are one (a chord).
        int next (bool playing, double beat, juce::int64 time, double sampleRate);
        void follow (bool playing, double beat);   // once per block

        // For the picture.
        std::atomic<int> step { -1 };              // the bar the song is at, -1 = it stands still
        std::atomic<int> usedStep { -1 }, usedVariant { -1 }, hits { 0 };

    private:
        juce::int64 place (double beat, double beats) const { return (juce::int64) std::floor (beat / beats + early / beats); }
        static constexpr double early = 0.02;      // a hit up to 10 ms (at 120 BPM) before a bar is meant for that bar

        std::array<std::atomic<juce::uint8>, Chaos::maxSteps> steps;
        std::atomic<int> count { Chaos::pageSteps };
        std::atomic<double> stepBeats { 1.0 };

        bool wasPlaying = false;
        juce::int64 lastPlace = std::numeric_limits<juce::int64>::min(), lastTime = std::numeric_limits<juce::int64>::min() / 2;
        int last = -1, used = -1;
    };
}
