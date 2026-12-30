#include "Patch.h"
#include "Dsp.h"

#include <bit>
#include <cstring>
#include <mutex>
#include "Stretch.h"

#include <cmath>

namespace hs
{
    juce::String sourceName (int source)
    {
        if (source == sourceVelocity) return "Velocity";
        if (source == sourceKey)      return "Pitch";   // of the played note
        if (source >= sourceChaos1)   return "Chaos " + juce::String (source - sourceChaos1 + 1);
        return "Macro " + juce::String (source + 1);
    }

    //==============================================================================
    float ParamDef::toNorm (float v) const
    {
        v = juce::jlimit (min, max, v);
        switch (scale)
        {
            case Scale::log:   return std::log (v / min) / std::log (max / min);
            case Scale::cubic: return std::cbrt ((v - min) / (max - min));
            case Scale::linear: break;
        }
        return (v - min) / (max - min);
    }

    float ParamDef::fromNorm (float n) const
    {
        n = juce::jlimit (0.0f, 1.0f, n);
        switch (scale)
        {
            case Scale::log:   return min * std::exp (n * std::log (max / min));
            case Scale::cubic: return min + (max - min) * n * n * n;
            case Scale::linear: break;
        }
        return min + (max - min) * n;
    }

    void ParamDef::fromNorm (float* n, int count) const
    {
        const float low = min, span = max - min;
        const auto all = [&] (auto map) { for (int i = 0; i < count; ++i) n[i] = map (std::max (0.0f, std::min (1.0f, n[i]))); };
        if (scale == Scale::log)
            all ([low, octaves = std::log2 (max / min)] (float x) { return low * dsp::quickExp2 (x * octaves); });
        else if (scale == Scale::cubic)
            all ([low, span] (float x) { return low + span * x * x * x; });
        else
            all ([low, span] (float x) { return low + span * x; });
    }

    juce::String ParamDef::text (float v) const
    {
        const auto sign = [] (float x) { return x > 0.0f ? "+" : ""; };
        // juce::String (v, 0) means "as many decimals as it takes", not none.
        const auto number = [] (float x, int decimals) { return decimals > 0 ? juce::String (x, decimals) : juce::String (juce::roundToInt (x)); };
        switch (unit)
        {
            case Unit::semitones: return sign (v) + juce::String (v, 2) + " st";
            case Unit::dB:        return v <= -59.95f ? juce::String ("-inf") : sign (v) + juce::String (v, 1) + " dB";
            case Unit::percent:   return number (v, std::abs (max - min) <= 100.0f ? 1 : 0) + " %";
            case Unit::ms:        return number (v, v < 10.0f ? 2 : v < 100.0f ? 1 : 0) + " ms";
            case Unit::seconds:   return juce::String (v, 2) + " s";
            case Unit::hz:        return v >= 1000.0f ? juce::String (v / 1000.0f, 2) + " kHz" : number (v, 0) + " Hz";
            case Unit::ratio:     return juce::String (v, 1) + ":1";
            case Unit::pan:       return std::abs (v) < 0.5f ? juce::String ("C")
                                                             : number (std::abs (v), 0) + (v < 0.0f ? " L" : " R");
            case Unit::count:     return juce::String (juce::roundToInt (v));
            case Unit::repeats:   return juce::roundToInt (v) == 0 ? juce::String ("Key") : juce::String (juce::roundToInt (v));
            case Unit::degrees:   return juce::String (juce::roundToInt (v)) + juce::String (juce::CharPointer_UTF8 ("\xc2\xb0"));
            case Unit::plain:     break;
        }
        return juce::String (v, 2);
    }

    float ParamDef::parse (const juce::String& s) const
    {
        const auto t = s.trim().toLowerCase();
        if (t.startsWith ("-inf"))
            return min;
        // A frequency ratio, as FM people think: x3, 2.5x, 3:2.
        if (unit == Unit::semitones && t.containsAnyOf ("x:"))
        {
            const auto bare = t.removeCharacters ("x");
            const float over = bare.upToFirstOccurrenceOf (":", false, false).getFloatValue(), under = bare.contains (":") ? bare.fromFirstOccurrenceOf (":", false, false).getFloatValue() : 1.0f;
            if (over > 0.0f && under > 0.0f)
                return juce::jlimit (min, max, 12.0f * std::log2 (over / under));
        }
        float v = t.getFloatValue();
        if (unit == Unit::hz && t.contains ("k"))
            v *= 1000.0f;
        if (unit == Unit::pan && t.contains ("l"))
            v = -std::abs (v);
        return juce::jlimit (min, max, v);
    }

    float ParamDef::rangeToUnits (float range) const
    {
        if (unit == Unit::semitones || unit == Unit::dB) return range * (max - min);
        if (unit == Unit::hz)                            return range * std::log2 (max / min);
        if (unit == Unit::count)                         return range * (max - min);
        return range * 100.0f;
    }

    float ParamDef::unitsToRange (float units) const
    {
        return juce::jlimit (0.0f, 1.0f, units / rangeToUnits (1.0f));
    }

    juce::String ParamDef::rangeText (float range) const
    {
        const float v = rangeToUnits (range);
        const auto number = std::abs (v - std::round (v)) < 0.05f ? juce::String (juce::roundToInt (v)) : juce::String (v, 1);
        return juce::String (juce::CharPointer_UTF8 ("\xc2\xb1")) + number
             + (unit == Unit::semitones ? " st" : unit == Unit::dB ? " dB" : unit == Unit::hz ? " oct" : unit == Unit::count ? "" : " %");
    }

    float ParamDef::defaultRange() const
    {
        if (unit == Unit::semitones || unit == Unit::dB) return unitsToRange (24.0f);
        if (unit == Unit::hz)                            return unitsToRange (4.0f);
        return unit == Unit::percent || unit == Unit::pan ? 1.0f : 0.5f;
    }

    std::vector<float> ParamDef::rangePresets() const
    {
        if (unit == Unit::semitones) return { 1.0f, 2.0f, 5.0f, 7.0f, 12.0f, 24.0f, 36.0f, 48.0f };
        if (unit == Unit::dB)        return { 3.0f, 6.0f, 12.0f, 24.0f, 48.0f };
        if (unit == Unit::hz)        return { 0.5f, 1.0f, 2.0f, 4.0f, 6.0f };
        if (unit == Unit::count)     return { 8.0f, 16.0f, 32.0f, 64.0f, 128.0f };
        return { 10.0f, 25.0f, 50.0f, 100.0f };
    }

    //==============================================================================
    const ModuleDef& defOf (ModuleType type)
    {
        using S = Scale;
        using U = Unit;
        static const std::array<ModuleDef, (size_t) ModuleType::numTypes> defs
        {{
            { "sample", "Sample", "Where the sound starts. Trim and fades are on the strip above the waveform",
              { { "pitch",   "Pitch",    -48.0f, 48.0f,   0.0f,   S::linear, U::semitones, true,  "Pitch in semitones. With Tape lower is also longer, with the other modes and with waves the length stays. Double-click the value to type, also a ratio: x3, 3:2" },
                { "gain",    "Gain",     -48.0f, 24.0f,   0.0f,   S::linear, U::dB,        true,  "Level into the effects (how hard distortion and compressors are hit)" },
                { "delay",   "Delay",      0.0f, 2000.0f, 0.0f,   S::cubic,  U::ms,        false, "Start delay of this layer (added to Sync)" },
                { "start",   "Start",      0.0f, 100.0f,  0.0f,   S::linear, U::percent,   false, "Where in the file playback starts" },
                { "end",     "End",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   false, "Where in the file playback ends" },
                { "fadein",  "Fade in",    0.0f, 5000.0f, 0.0f,   S::cubic,  U::ms,        false, "Fade at the start" },
                { "fadeout", "Fade out",   0.0f, 5000.0f, 0.0f,   S::cubic,  U::ms,        false, "Fade before the end point" },
                { "fadeincurve",  "Fade in shape",  -1.0f, 1.0f, 0.0f, S::linear, U::plain, false, "Shape of the fade in" },
                { "fadeoutcurve", "Fade out shape", -1.0f, 1.0f, 0.0f, S::linear, U::plain, false, "Shape of the fade out" },
                { "length",  "Length",    10.0f, 1000.0f, 100.0f, S::log,    U::percent,   true,  "Length without changing the pitch. Touching it switches Tape to Clean" },
                { "attack",  "Attack",     0.0f, 5000.0f, 0.0f,   S::cubic,  U::ms,        false, "Time to full level" },
                { "decay",   "Decay",      0.0f, 5000.0f, 150.0f, S::cubic,  U::ms,        false, "Time from full level down to Sustain" },
                { "sustain", "Sustain",    0.0f, 100.0f,  100.0f, S::linear, U::percent,   false, "Level while the key is held" },
                { "release", "Release",    0.0f, 5000.0f, 80.0f,  S::cubic,  U::ms,        false, "Time to silence once the key is let go" },
                { "attackcurve",  "Attack shape",  -1.0f, 1.0f, 0.0f,  S::linear, U::plain, false, "Shape of the attack" },
                { "decaycurve",   "Decay shape",   -1.0f, 1.0f, 0.35f, S::linear, U::plain, false, "Shape of the decay" },
                { "releasecurve", "Release shape", -1.0f, 1.0f, 0.35f, S::linear, U::plain, false, "Shape of the release" },
                { "phase",   "Phase",      0.0f, 360.0f,  0.0f,   S::linear, U::degrees,   false, "Where in its cycle the wave starts, on every hit. With noise: which part of it. Move it with Chaos and no two hits are the same" },
                { "loopstart",   "Loop start",  0.0f, 100.0f,   0.0f,     S::linear, U::percent, true, "Where in the file the loop begins. An envelope or Chaos moves it on from one round to the next" },
                { "looplength",  "Loop length", 1.0f, 20000.0f, 20000.0f, S::log,    U::ms,      true, "How long one round is, never past the end of the sample. Under 30 ms it turns into a tone. With Sync, envelopes and modulation still bend it from there" },
                { "loopfade",    "Crossfade",   0.0f, 500.0f,   5.0f,     S::cubic,  U::ms,      false, "How long the end of one round and the start of the next overlap. 0 is a hard cut" },
                { "looprepeats", "Rounds",      0.0f, 64.0f,    0.0f,     S::linear, U::repeats, false, "How often it goes round before the rest of the sample plays. Key: for as long as the key is held" } },
              { { "reverse",  "Direction", { "Forward", "Reverse" }, 0 },
                { "keytrack", "Notes", { "Fixed", "Follow" }, 1 },
                { "sync",     "Sync", { "Off", "1/64", "1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4" }, 0 },
                { "amp",      "Level", { "Fades", "ADSR" }, 0 },
                { "stretch",  "Length", { "Tape", "Clean", "Smooth", "Grains short", "Grains long" }, 0 },
                { "loop",     "Loop", { "Off", "Sustain", "Loop" }, 0 },
                { "loopsync", "Loop sync", { "Free", "1/64", "1/32", "1/16T", "1/16", "1/8T", "1/8", "1/4", "1/2", "1/1" }, 0 } },
              sampleP::stretch, { sampleP::pitch, sampleP::length, sampleP::gain },
              { { false, sampleP::delay }, { true, sampleP::sync }, { true, sampleP::keytrack }, { true, sampleP::amp } } },
            { "control", "Control", "Level, position and width, wherever you need them in the chain",
              { { "volume",  "Volume",   -60.0f, 12.0f,   0.0f,   S::linear, U::dB,        true,  "Level" },
                { "pan",     "Pan",     -100.0f, 100.0f,  0.0f,   S::linear, U::pan,       true,  "Left / right balance" },
                { "width",   "Width",      0.0f, 200.0f,  100.0f, S::linear, U::percent,   true,  "Stereo width: 0 % is mono" } },
              { { "polarity", "Polarity", { "Normal", "Inverted" }, 0 } },
              -1, { ctrlP::volume, ctrlP::pan }, { { false, ctrlP::width }, { true, ctrlP::polarity } } },
            { "distortion", "Distortion", "Waveshaper, 4x oversampled. Draw your own curve from its menu",
              { { "drive",   "Drive",      0.0f, 48.0f,   12.0f,  S::linear, U::dB,        true,  "Gain into the shaper" },
                { "bias",    "Bias",    -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Pushes the wave off centre: even harmonics" },
                { "lowkeep", "Low keep",  20.0f, 1000.0f, 20.0f,  S::log,    U::hz,        true,  "Everything below this stays clean (20 Hz = off)" },
                { "tone",    "Tone",     500.0f, 20000.0f, 20000.0f, S::log, U::hz,        true,  "Low-pass after the shaper (20 kHz = off)" },
                { "out",     "Out",      -36.0f, 12.0f,   0.0f,   S::linear, U::dB,        true,  "Level of the distorted signal" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / distorted" } },
              { { "mode", "Shape", { "Soft", "Hard", "Fold", "Drawn" }, 0 } },
              distP::mode, { distP::drive, distP::mix },
              { { false, distP::bias }, { false, distP::lowKeep }, { false, distP::tone }, { false, distP::out } } },
            { "compressor", "Compressor", "Peak compressor. Lookahead costs no latency: the hit is known in advance",
              { { "threshold", "Threshold", -60.0f, 0.0f,  -18.0f, S::linear, U::dB,       true,  "Level where compression starts" },
                { "ratio",   "Ratio",      1.0f, 30.0f,   4.0f,   S::log,    U::ratio,     true,  "How hard it compresses" },
                { "attack",  "Attack",    0.05f, 200.0f,  5.0f,   S::log,    U::ms,        true,  "Longer lets the transient through" },
                { "release", "Release",    2.0f, 1000.0f, 80.0f,  S::log,    U::ms,        true,  "How fast the gain comes back" },
                { "makeup",  "Makeup",     0.0f, 36.0f,   0.0f,   S::linear, U::dB,        true,  "Gain after compression" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / compressed" } },
              { { "lookahead", "Lookahead", { "No lookahead", "2 ms ahead", "8 ms ahead" }, 0 } },
              compP::lookahead, { compP::threshold, compP::ratio },
              { { false, compP::attack }, { false, compP::release }, { false, compP::makeup }, { false, compP::mix } } },
            { "filter", "Filter", "Sweepable filter, exact to the sample even on fast envelopes",
              { { "cutoff",  "Cutoff",    20.0f, 20000.0f, 2000.0f, S::log,  U::hz,        true,  "Filter frequency" },
                { "reso",    "Reso",       0.0f, 100.0f,  10.0f,  S::linear, U::percent,   true,  "Resonance" },
                { "spread",  "Spread",  -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Moves left and right apart, up to an octave each way" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / filtered" } },
              { { "shape", "Type", { "Low-pass 12", "Low-pass 24", "High-pass 12", "High-pass 24", "Band-pass 12", "Band-pass 24", "Notch 12", "Notch 24" }, 1 } },
              filtP::shape, { filtP::cutoff, filtP::resonance }, { { false, filtP::spread }, { false, filtP::mix } } },
            { "eq", "EQ", "Low shelf, bell and high shelf",
              { { "lowfreq",  "Low at",   20.0f, 1000.0f, 100.0f, S::log,    U::hz,        true,  "Low shelf frequency" },
                { "lowgain",  "Low",     -24.0f, 24.0f,   0.0f,   S::linear, U::dB,        true,  "Low shelf gain" },
                { "midfreq",  "Mid at",   50.0f, 15000.0f, 800.0f, S::log,   U::hz,        true,  "Bell frequency" },
                { "midgain",  "Mid",     -24.0f, 24.0f,   0.0f,   S::linear, U::dB,        true,  "Bell gain" },
                { "midq",     "Mid Q",     0.2f, 20.0f,   1.0f,   S::log,    U::plain,     true,  "Bell width: higher is narrower" },
                { "highfreq", "High at", 1000.0f, 20000.0f, 8000.0f, S::log, U::hz,        true,  "High shelf frequency" },
                { "highgain", "High",    -24.0f, 24.0f,   0.0f,   S::linear, U::dB,        true,  "High shelf gain" } },
              {},
              -1, { eqP::lowGain, eqP::midGain, eqP::highGain },
              { { false, eqP::lowFreq }, { false, eqP::midFreq }, { false, eqP::highFreq }, { false, eqP::midQ } } },
            { "transient", "Transient", "Turns the attack and the body up or down, whatever the level",
              { { "attack",  "Attack",  -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Attack: up to 15 dB either way" },
                { "sustain", "Sustain", -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Body and tail: up to 15 dB either way" },
                { "speed",   "Speed",      2.0f, 100.0f,  15.0f,  S::log,    U::ms,        false, "How long the attack is" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / shaped" } },
              {},
              -1, { transP::attack, transP::sustain }, { { false, transP::speed }, { false, transP::mix } } },
            { "reverb", "Reverb", "Dense stereo reverb",
              { { "size",    "Size",       5.0f, 100.0f,  40.0f,  S::linear, U::percent,   false, "Room size" },
                { "decay",   "Decay",      0.1f, 10.0f,   0.8f,   S::log,    U::seconds,   true,  "Time to fall by 60 dB" },
                { "predelay","Pre-delay",  0.0f, 200.0f,  0.0f,   S::cubic,  U::ms,        false, "Gap before the reverb" },
                { "damp",    "Damp",     500.0f, 20000.0f, 7000.0f, S::log,  U::hz,        true,  "Highs above this die faster" },
                { "lowcut",  "Low cut",   20.0f, 1000.0f, 120.0f, S::log,    U::hz,        true,  "Keeps lows out of the reverb" },
                { "mix",     "Mix",        0.0f, 100.0f,  25.0f,  S::linear, U::percent,   true,  "At 50 % dry and reverb are both at full level" } },
              {},
              -1, { revP::decay, revP::mix },
              { { false, revP::size }, { false, revP::preDelay }, { false, revP::damp }, { false, revP::lowCut } } },
            { "ringmod", "Ring Mod", "Multiplies the sound by a wave: bells, metal, robots, and tremolo when it is slow. 4x oversampled",
              { { "freq",    "Frequency",  1.0f, 12000.0f, 220.0f, S::log,   U::hz,        true,  "Frequency of the wave" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / modulated" },
                { "spread",  "Spread",  -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Moves the left and right frequency apart, up to an octave each way" },
                { "carrier", "Carrier",    0.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "0 % is ring modulation; towards 100 % the original pitch stays in (amplitude modulation)" },
                { "phase",   "Phase",      0.0f, 360.0f,  0.0f,   S::linear, U::degrees,   false, "Where the wave starts: 90 degrees keeps the attack of a drum" } },
              { { "shape", "Shape", { "Sine", "Triangle", "Square" }, 0 },
                { "notes", "Notes", { "Fixed", "Follow" }, 0 } },
              ringP::shape, { ringP::freq, ringP::mix },
              { { false, ringP::spread }, { false, ringP::carrier }, { false, ringP::phase }, { true, ringP::notes } } },
            { "allpass", "Allpass", "Up to 128 allpass filters in a row: smears the sound around one frequency into zaps and laser kicks. Mix below 100 % makes notches",
              { { "freq",    "Frequency", 20.0f, 20000.0f, 150.0f, S::log,   U::hz,        true,  "Frequencies around this one come out latest" },
                { "stages",  "Stages",     0.0f, 128.0f,  30.0f,  S::linear, U::count,     true,  "How many filters: more is a longer smear" },
                { "pinch",   "Pinch",      0.1f, 9.0f,    0.7f,   S::log,    U::plain,     true,  "Higher smears a narrower range, for longer" },
                { "spread",  "Spread",  -100.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Moves the left and right frequency apart, up to an octave each way" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "100 % only smears; in between, notches appear" } },
              {},
              -1, { apP::freq, apP::stages }, { { false, apP::pinch }, { false, apP::spread }, { false, apP::mix } } },
            { "erode", "Erode", "Digital grit from noise. The first three modes shake a tiny delay with noise or a sine; Add puts noise on top instead",
              { { "amount",  "Amount",     0.0f, 100.0f,  35.0f,  S::linear, U::percent,   true,  "How rough it gets" },
                { "freq",    "Frequency", 20.0f, 20000.0f, 5000.0f, S::log,  U::hz,        true,  "Where the noise (or the sine) sits" },
                { "width",   "Width",      0.0f, 100.0f,  50.0f,  S::linear, U::percent,   true,  "Narrow whistle to wide hiss" },
                { "follow",  "Follow",     0.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "How closely the effect follows the level of the sound" },
                { "take",    "Take",       1.0f, 64.0f,   1.0f,   S::linear, U::count,     false, "Another roll of the same noise. Assign Velocity for hits that differ" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / eroded" } },
              { { "mode", "Mode", { "Noise", "Wide noise", "Sine", "Add noise", "Add wide" }, 0 } },
              erodeP::mode, { erodeP::amount, erodeP::freq },
              { { false, erodeP::width }, { false, erodeP::follow }, { false, erodeP::take }, { false, erodeP::mix } } },
            { "fm", "FM", "Another layer, or the sound itself, shakes this sound's place in time: bells, growl, metal. 4x oversampled",
              { { "depth",   "Depth",      0.0f, 40.0f,   0.4f,   S::cubic,  U::ms,        true,  "How far the sound is moved either way at full level of the source. Low sounds need more" },
                { "tone",    "Tone",      20.0f, 20000.0f, 20000.0f, S::log, U::hz,        true,  "Low-pass on the source: lower is smoother and less noisy (20 kHz = off)" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / modulated" },
                { "spread",  "Spread",     0.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "Moves left and right differently, at 100 % in opposite directions" } },
              { { "taken", "Taken", { "After FX", "Sample" }, 0 },
                { "uses",  "Uses", { "Wave", "Level", "Inverse" }, 0 } },
              -1, { fmP::depth, fmP::tone },
              { { false, fmP::mix }, { false, fmP::spread }, { true, modP::taken }, { true, modP::uses } } },
            { "am", "AM", "Multiplies this sound by another layer, or by itself. With Uses on Level it is a gate that the other sound opens, with Inverse one that it closes. 4x oversampled",
              { { "level",   "Level",    -24.0f, 36.0f,   6.0f,   S::linear, U::dB,        true,  "Level of the source" },
                { "carrier", "Carrier",    0.0f, 100.0f,  0.0f,   S::linear, U::percent,   true,  "0 % is ring modulation; towards 100 % the original sound stays in (amplitude modulation)" },
                { "tone",    "Tone",      20.0f, 20000.0f, 20000.0f, S::log, U::hz,        true,  "Low-pass on the source (20 kHz = off)" },
                { "mix",     "Mix",        0.0f, 100.0f,  100.0f, S::linear, U::percent,   true,  "Dry / modulated" } },
              { { "taken", "Taken", { "After FX", "Sample" }, 0 },
                { "uses",  "Uses", { "Wave", "Level", "Inverse" }, 0 } },
              -1, { amP::level, amP::carrier },
              { { false, amP::tone }, { false, amP::mix }, { true, modP::taken }, { true, modP::uses } } }
        }};
        return defs[(size_t) type];
    }

    //==============================================================================
    float bend (float x, float curve)
    {
        if (std::abs (curve) < 0.001f)
            return x;
        const float k = curve * 8.0f;
        return (std::exp (k * x) - 1.0f) / (std::exp (k) - 1.0f);
    }

    float Adsr::held (float time) const
    {
        if (time < attack)
            return bend (time / attack, attackCurve);
        if (time < attack + decay)
            return sustain + (1.0f - sustain) * bend (1.0f - (time - attack) / decay, decayCurve);
        return sustain;
    }

    float Envelope::offsetAt (float ms) const
    {
        if (points.empty())
            return 0.0f;
        if (ms < points.front().ms)
            return points.front().offset;
        for (size_t i = points.size(); i-- > 0;)
        {
            if (ms < points[i].ms)
                continue;
            if (i + 1 == points.size())
                return points[i].offset;
            const auto& a = points[i];
            const auto& b = points[i + 1];
            return a.offset + (b.offset - a.offset) * bend ((ms - a.ms) / (b.ms - a.ms), a.curve);
        }
        return points.front().offset;
    }

    float modulatedNorm (const ParamDef& d, const Param& p, const SourceValues& sources)
    {
        float n = d.toNorm (p.value);
        for (size_t i = 0; i < numSources; ++i)
            n += p.mod[i] * sources[i];
        return n;
    }

    Module Module::create (ModuleType type, juce::uint32 newId)
    {
        Module m;
        m.type = type;
        m.id = newId;
        const auto& d = defOf (type);
        for (size_t i = 0; i < d.params.size(); ++i)
            m.params[i].value = d.params[i].def;
        for (size_t i = 0; i < d.choices.size(); ++i)
            m.choices[i] = d.choices[i].def;
        if (type == ModuleType::distortion)
            m.shape = { { 0.0f, 0.0f }, { 0.35f, 0.7f }, { 1.0f, 1.0f } };
        return m;
    }

    //==============================================================================
    static juce::AudioFormatManager& formats()
    {
        static juce::AudioFormatManager manager;
        static const bool registered = [] { manager.registerBasicFormats(); return true; }();
        juce::ignoreUnused (registered);
        return manager;
    }

    void Peaks::update (const float* left, const float* right, size_t from, size_t to)
    {
        if (low.size() * size < to)
            resize (to);
        for (size_t bin = from / size; bin * size < to; ++bin)
        {
            float a = left[bin * size], b = a;
            for (size_t i = bin * size; i < std::min (to, (bin + 1) * size); ++i)
            {
                a = std::min (a, std::min (left[i], right[i]));
                b = std::max (b, std::max (left[i], right[i]));
            }
            low[bin] = a;
            high[bin] = b;
        }
    }

    void SampleData::analyse()
    {
        onsets = findOnsets (audio.getReadPointer (0), audio.getReadPointer (1), length(), sampleRate);
        peaks.update (audio.getReadPointer (0), audio.getReadPointer (1), 0, (size_t) length());
    }

    void SampleData::shareChannels()
    {
        const int size = length();
        if (size == 0 || std::memcmp (audio.getReadPointer (0), audio.getReadPointer (1), (size_t) size * sizeof (float)) != 0)
            return;
        once.setSize (1, size);
        once.copyFrom (0, 0, audio, 0, 0, size);
        float* both[] { once.getWritePointer (0), once.getWritePointer (0) };
        audio.setDataToReferTo (both, 2, size);
    }

    namespace
    {
        // Every sample that is loaded anywhere in this process, by its content.
        struct LoadedSamples
        {
            struct Entry { juce::uint64 hash; size_t bytes; juce::String name, path; std::weak_ptr<const SampleData> sample; };
            std::mutex lock;
            std::vector<Entry> all;

            static LoadedSamples& get()
            {
                static LoadedSamples samples;
                return samples;
            }

            static juce::uint64 hashOf (const juce::MemoryBlock& data)
            {
                const auto* p = static_cast<const char*> (data.getData());
                juce::uint64 a = 0x9e3779b97f4a7c15ull, b = 0xc2b2ae3d27d4eb4full;
                size_t i = 0;
                for (; i + 16 <= data.getSize(); i += 16)
                {
                    juce::uint64 w[2];
                    std::memcpy (w, p + i, 16);
                    a = std::rotl ((a ^ w[0]) * 0xff51afd7ed558ccdull, 29);
                    b = std::rotl ((b ^ w[1]) * 0xc4ceb9fe1a85ec53ull, 31);
                }
                for (; i < data.getSize(); ++i)
                    a = (a ^ (juce::uint8) p[i]) * 0x100000001b3ull;
                a ^= std::rotl (b, 17) + data.getSize();
                return (a ^ (a >> 32)) * 0x9fb21c651e98df25ull;
            }
        };
    }

    SamplePtr SampleData::fromMemory (const juce::MemoryBlock& bytes, const juce::String& name, const juce::String& path)
    {
        auto& loaded = LoadedSamples::get();
        const auto hash = LoadedSamples::hashOf (bytes);
        {
            const std::lock_guard hold (loaded.lock);
            std::erase_if (loaded.all, [] (auto& e) { return e.sample.expired(); });
            for (auto& e : loaded.all)
                if (e.hash == hash && e.bytes == bytes.getSize() && e.name == name && e.path == path)
                    if (auto there = e.sample.lock())
                        return there;
        }

        std::unique_ptr<juce::AudioFormatReader> reader (
            formats().createReaderFor (std::make_unique<juce::MemoryInputStream> (bytes, false)));
        if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0 || reader->numChannels == 0)
            return nullptr;

        const int length = (int) juce::jmin ((juce::int64) (maxSeconds * reader->sampleRate), reader->lengthInSamples);
        auto data = std::make_shared<SampleData>();
        data->audio.setSize (2, length);
        data->audio.clear();
        if (! reader->read (&data->audio, 0, length, 0, true, true))
            return nullptr;
        if (reader->numChannels == 1)
            data->audio.copyFrom (1, 0, data->audio, 0, 0, length);
        data->shareChannels();

        data->sampleRate = reader->sampleRate;
        data->name = name;
        data->path = path;
        if (bytes.getSize() <= maxEmbeddedBytes)
            data->fileBytes = bytes;
        data->analyse();
        const std::lock_guard hold (loaded.lock);
        loaded.all.push_back ({ hash, bytes.getSize(), name, path, data });
        return data;
    }

    SamplePtr SampleData::fromFile (const juce::File& file, juce::String& error)
    {
        if (file.getSize() > (juce::int64) 512 * 1024 * 1024)
        {
            error = file.getFileName() + " is too big for a one-shot";
            return nullptr;
        }
        juce::MemoryBlock bytes;
        if (! file.loadFileAsData (bytes))
        {
            error = "Can't open " + file.getFileName();
            return nullptr;
        }
        auto data = fromMemory (bytes, file.getFileNameWithoutExtension(), file.getFullPathName());
        if (data == nullptr)
            error = "Can't read " + file.getFileName() + " (WAV, AIFF, FLAC, OGG or MP3)";
        return data;
    }

    SamplePtr SampleData::generate (Wave wave, double ms, int rootNote)
    {
        auto data = std::make_shared<SampleData>();
        data->sampleRate = 48000.0;
        data->wave = wave;
        data->name = waveName (wave);
        data->frequency = 440.0 * std::exp2 ((rootNote - 69) / 12.0);
        const int size = (int) std::llround (juce::jlimit (1.0, maxSeconds * 1000.0, ms) * 0.001 * data->sampleRate);
        data->audio.setSize (2, size);
        for (int ch = 0; ch < 2; ++ch)
        {
            float* out = data->audio.getWritePointer (ch);
            if (isNoise (wave))
            {
                const auto& noise = Noise::get (wave);
                for (int i = 0; i < size; ++i)
                    out[i] = (ch == 0 ? noise.left : noise.right)[(size_t) (i & (Noise::size - 1))];
            }
            else
            {
                const Tone tone (wave);
                const double step = data->frequency / data->sampleRate;
                const auto level = Tone::levelFor ((float) (0.5 / step));
                for (int i = 0; i < size; ++i)
                    out[i] = tone.at (step * i, level);
            }
        }
        data->shareChannels();
        data->peaks.update (data->audio.getReadPointer (0), data->audio.getReadPointer (1), 0, (size_t) size);
        return data;
    }

    //==============================================================================
    Patch::Patch()
    {
        for (int i = 0; i < numMacros; ++i)
            macroNames[(size_t) i] = "Macro " + juce::String (i + 1);
    }

    Layer& Patch::addLayer (SamplePtr sample)
    {
        Layer layer;
        layer.sample = std::move (sample);
        layer.source = Module::create (ModuleType::sample, nextId++);
        layers.push_back (std::move (layer));
        return layers.back();
    }

    double Patch::longestMs (int except) const
    {
        double longest = 0.0;
        for (int i = 0; i < (int) layers.size(); ++i)
        {
            const auto& l = layers[(size_t) i];
            if (i == except || l.sample == nullptr)
                continue;
            const auto value = [&l] (int p) { return (double) l.source.params[(size_t) p].value; };
            const bool tape = l.sample->wave == Wave::none && l.source.choices[sampleP::stretch] == 0;
            const double played = l.sample->lengthMs() * 0.01 * std::max (0.0, value (sampleP::end) - value (sampleP::start));
            longest = std::max (longest, value (sampleP::delay) + (tape ? played / std::exp2 (value (sampleP::pitch) / 12.0) : played * 0.01 * value (sampleP::length)));
        }
        return longest;
    }

    Layer& Patch::addWave (Wave wave, int layer)
    {
        const bool fresh = layer < 0;
        double ms = longestMs (layer);
        if (ms <= 0.0)
            ms = ! fresh && layers[(size_t) layer].sample != nullptr ? layers[(size_t) layer].sample->lengthMs() : 1000.0;
        auto sample = SampleData::generate (wave, std::min (20000.0, ms), rootNote);
        auto& l = fresh ? addLayer (nullptr) : layers[(size_t) layer];
        const bool wasWave = l.sample != nullptr && l.sample->wave != Wave::none;
        l.sample = std::move (sample);
        l.missingFile.clear();
        if (! wasWave)
        {
            // Its own length and no click where it is cut off. Noise has no pitch to follow the keys with.
            for (int p : { sampleP::start, sampleP::end, sampleP::length })
                l.source.params[(size_t) p] = Module::create (ModuleType::sample, 0).params[(size_t) p];
            if (l.source.params[sampleP::fadeOut].value == 0.0f)
                l.source.params[sampleP::fadeOut].value = 5.0f;
        }
        if (fresh)
        {
            l.volume = -12.0f;   // at full level it would drown everything
            l.source.choices[sampleP::keytrack] = isNoise (wave) ? 0 : 1;
        }
        return l;
    }

    void Patch::setRoot (int note)
    {
        rootNote = note;
        for (auto& l : layers)
            if (l.sample != nullptr && l.sample->wave != Wave::none && ! isNoise (l.sample->wave))
                l.sample = SampleData::generate (l.sample->wave, l.sample->lengthMs(), note);
    }

    std::vector<Module>& Patch::effectsOf (int layer)
    {
        return layer < 0 ? sumEffects : layers[(size_t) layer].effects;
    }

    const std::vector<Module>& Patch::effectsOf (int layer) const
    {
        return layer < 0 ? sumEffects : layers[(size_t) layer].effects;
    }

    Module& Patch::addEffect (int layer, int position, ModuleType type)
    {
        auto& list = effectsOf (layer);
        const auto at = list.begin() + juce::jlimit (0, (int) list.size(), position);
        return *list.insert (at, Module::create (type, nextId++));
    }

    const Module* Patch::find (juce::uint32 moduleId) const
    {
        for (auto& l : layers)
        {
            if (l.source.id == moduleId) return &l.source;
            for (auto& m : l.effects)
                if (m.id == moduleId) return &m;
        }
        for (auto& m : sumEffects)
            if (m.id == moduleId) return &m;
        return nullptr;
    }

    Module* Patch::find (juce::uint32 moduleId)
    {
        return const_cast<Module*> (std::as_const (*this).find (moduleId));
    }

    bool Layer::loopsByKey() const
    {
        const auto& p = source.params[sampleP::loopRepeats];
        return loops() && (juce::roundToInt (p.value) == 0 || std::any_of (p.mod.begin(), p.mod.end(), [] (float m) { return m != 0.0f; }));
    }

    double Layer::playedMs() const
    {
        const auto& p = source.params;
        return sample == nullptr ? 0.0 : sample->lengthMs() * 0.01 * std::max (0.0f, p[sampleP::end].value - p[sampleP::start].value);
    }

    double Layer::loopLengthMs (double bpm) const
    {
        const auto& p = source.params;
        if (source.choices[sampleP::loopSync] == 0)
            return p[sampleP::loopLength].value;
        const bool tape = source.choices[sampleP::stretch] == 0 && sample != nullptr && sample->wave == Wave::none;
        return noteValueMs (source.choices[sampleP::loopSync], bpm) * (tape ? std::exp2 (p[sampleP::pitch].value / 12.0) : 100.0 / p[sampleP::length].value);
    }

    void Layer::setLoop (LoopMode mode, double bpm)
    {
        auto& p = source.params;
        const bool reversed = source.choices[sampleP::reverse] == 1;
        const float whole = (float) playedMs(), from = reversed ? p[sampleP::end].value : p[sampleP::start].value;
        const bool untouched = p[sampleP::loopLength].value >= whole - 0.5f || p[sampleP::loopLength].value >= defOf (ModuleType::sample).params[sampleP::loopLength].def;
        source.choices[sampleP::loop] = mode;
        if (! untouched || mode == loopOff || sample == nullptr)
            return;
        const float span = p[sampleP::end].value - p[sampleP::start].value;
        p[sampleP::loopStart].value = mode == loopFull ? from : from + (reversed ? -0.4f : 0.4f) * span;
        p[sampleP::loopLength].value = std::max (1.0f, mode == loopFull ? whole : whole * 0.5f);
        if (mode == loopSustain)
            findSeam (bpm);
    }

    void Layer::findSeam (double bpm)
    {
        if (sample == nullptr || sample->wave != Wave::none)
            return;
        auto& p = source.params;
        const bool reversed = source.choices[sampleP::reverse] == 1, synced = source.choices[sampleP::loopSync] != 0;
        const double rate = sample->sampleRate * 0.001;
        const int length = sample->length();
        std::vector<float> mono ((size_t) length);
        for (int i = 0; i < length; ++i)
            mono[(size_t) i] = 0.5f * (sample->audio.getSample (0, reversed ? length - 1 - i : i) + sample->audio.getSample (1, reversed ? length - 1 - i : i));
        // In the direction of playback from here on.
        const auto percent = [&] (float v) { return (reversed ? 100.0 - v : (double) v) * 0.01 * length; };
        const int first = (int) percent (reversed ? p[sampleP::end].value : p[sampleP::start].value), last = (int) percent (reversed ? p[sampleP::start].value : p[sampleP::end].value);
        const int size = (int) std::min (loopLengthMs (bpm) * rate, (double) (last - first)), from = juce::jlimit (first, std::max (first, last - 16), (int) percent (p[sampleP::loopStart].value));
        const int window = (int) juce::jlimit (32.0, 40.0 * rate, std::max (12.0 * rate, (double) p[sampleP::loopFade].value * rate)), half = window / 2;
        const int reach = std::min (size / 4, (int) (40.0 * rate));   // enough for a cycle of 25 Hz

        const auto alike = [&] (int a, int b)
        {
            double ab = 0.0, aa = 1.0e-9, bb = 1.0e-9;
            for (int i = -half; i < half; ++i)
            {
                const float x = juce::isPositiveAndBelow (a + i, length) ? mono[(size_t) (a + i)] : 0.0f, y = juce::isPositiveAndBelow (b + i, length) ? mono[(size_t) (b + i)] : 0.0f;
                ab += x * y; aa += x * x; bb += y * y;
            }
            return 2.0 * ab / (aa + bb);   // the level counts as well
        };
        int best = 0;
        double most = -10.0;
        for (int move = -reach; move <= reach; ++move)
        {
            const int a = synced ? from + move : from, b = from + size + move;
            if (a < first || b > last || b - a < 8)
                continue;
            if (const double score = alike (a, b) - 0.05 * std::abs (move) / std::max (1, reach); score > most)
            {
                most = score;
                best = move;
            }
        }
        if (synced)
            p[sampleP::loopStart].value = (float) (reversed ? 100.0 - (from + best) * 100.0 / length : (from + best) * 100.0 / length);
        else
            p[sampleP::loopLength].value = (float) ((size + best) / rate);
    }

    const Layer* Patch::layerOf (juce::uint32 sourceId) const
    {
        for (auto& l : layers)
            if (l.source.id == sourceId && l.sample != nullptr)
                return &l;
        return nullptr;
    }

    bool Patch::audible (int index) const
    {
        const auto& l = layers[(size_t) index];
        bool anySolo = false;
        for (auto& other : layers)
            anySolo = anySolo || other.solo;
        return l.sample != nullptr && ! l.mute && (! anySolo || l.solo);
    }

    double noteValueMs (int choice, double bpm)
    {
        static constexpr double beats[] { 0.0, 1.0 / 16.0, 1.0 / 8.0, 1.0 / 6.0, 1.0 / 4.0, 1.0 / 3.0, 1.0 / 2.0, 1.0, 2.0, 4.0 };
        return beats[juce::jlimit (0, 9, choice)] * 60000.0 / juce::jmax (20.0, bpm);
    }

    //==============================================================================
    // Saving. Only what differs from the defaults is written; ids below must stay as they are.
    static juce::Identifier sourceId (int source)
    {
        return source == sourceVelocity ? juce::Identifier ("mod_velocity")
             : source == sourceKey      ? juce::Identifier ("mod_key")
             : source >= sourceChaos1   ? juce::Identifier ("mod_chaos" + juce::String (source - sourceChaos1 + 1))
                                        : juce::Identifier ("mod_macro" + juce::String (source + 1));
    }

    // Version 1 (the first prototype) had eight macros, numbered sources and a fixed Output block.
    static juce::var readSource (const juce::ValueTree& t, int source)
    {
        if (source >= sourceChaos1)
            return t.getProperty (sourceId (source), 0.0f);
        const int old = source == sourceVelocity ? 8 : source == sourceKey ? 9 : source;
        return t.getProperty (sourceId (source), t.getProperty ("mod" + juce::String (old), 0.0f));
    }

    static juce::ValueTree moduleTree (const Module& m)
    {
        const auto& d = m.def();
        juce::ValueTree t ("MODULE");
        t.setProperty ("type", d.id, nullptr);
        t.setProperty ("id", (juce::int64) m.id, nullptr);
        if (! m.on)
            t.setProperty ("on", false, nullptr);
        for (size_t i = 0; i < d.choices.size(); ++i)
            if (m.choices[i] != d.choices[i].def)
                t.setProperty (juce::String ("c_") + d.choices[i].id, m.choices[i], nullptr);

        for (size_t i = 0; i < d.params.size(); ++i)
        {
            const auto& p = m.params[i];
            Param fresh;
            fresh.value = d.params[i].def;
            if (p == fresh)
                continue;

            juce::ValueTree pt ("PARAM");
            pt.setProperty ("id", d.params[i].id, nullptr);
            pt.setProperty ("value", p.value, nullptr);
            for (int s = 0; s < numSources; ++s)
                if (p.mod[(size_t) s] != 0.0f)
                    pt.setProperty (sourceId (s), p.mod[(size_t) s], nullptr);
            if (! (p.env == Envelope {}))
            {
                juce::ValueTree e ("ENV");
                e.setProperty ("range", p.env.range, nullptr);
                e.setProperty ("on", p.env.on, nullptr);
                for (auto& q : p.env.points)
                {
                    juce::ValueTree pointTree ("P");
                    pointTree.setProperty ("ms", q.ms, nullptr);
                    pointTree.setProperty ("offset", q.offset, nullptr);
                    if (q.curve != 0.0f)
                        pointTree.setProperty ("curve", q.curve, nullptr);
                    e.appendChild (pointTree, nullptr);
                }
                pt.appendChild (e, nullptr);
            }
            t.appendChild (pt, nullptr);
        }

        if (m.listensTo != 0)
            t.setProperty ("listens", (juce::int64) m.listensTo, nullptr);
        for (auto& q : m.shape)
        {
            juce::ValueTree s ("SHAPE");
            s.setProperty ("x", q.x, nullptr);
            s.setProperty ("y", q.y, nullptr);
            t.appendChild (s, nullptr);
        }
        return t;
    }

    static float finite (const juce::var& v, float fallback)
    {
        const float f = (float) v;
        return std::isfinite (f) ? f : fallback;
    }

    static bool readModule (const juce::ValueTree& t, Module& out, juce::uint32& nextId)
    {
        const auto type = t["type"].toString().replace ("output", "control");
        int index = -1;
        for (int i = 0; i < (int) ModuleType::numTypes; ++i)
            if (type == defOf ((ModuleType) i).id)
                index = i;
        if (index < 0)
            return false;

        const auto id = (juce::uint32) (juce::int64) t["id"];
        out = Module::create ((ModuleType) index, id);
        nextId = juce::jmax (nextId, id + 1);
        out.on = t.getProperty ("on", true);
        if (out.canListen())
            out.listensTo = (juce::uint32) (juce::int64) t["listens"];
        const auto& d = out.def();
        for (size_t i = 0; i < d.choices.size(); ++i)
            out.choices[i] = juce::jlimit (0, d.choices[i].options.size() - 1,
                                           (int) t.getProperty (juce::String ("c_") + d.choices[i].id, d.choices[i].def));

        if (out.type == ModuleType::filter && t.hasProperty ("c_type"))
            out.choices[filtP::shape] = juce::jlimit (0, 7, (int) t["c_type"] * 2 + 1);
        if (out.type == ModuleType::filter && t.hasProperty ("c_slope"))
            out.choices[filtP::shape] &= ~1;   // only 12 dB/oct was ever written

        std::vector<ShapePoint> shape;
        for (auto child : t)
        {
            if (child.hasType ("SHAPE"))
                shape.push_back ({ juce::jlimit (0.0f, 1.0f, finite (child["x"], 0.0f)),
                                   juce::jlimit (0.0f, 1.0f, finite (child["y"], 0.0f)) });
            if (! child.hasType ("PARAM"))
                continue;
            for (size_t i = 0; i < d.params.size(); ++i)
            {
                if (child["id"].toString() != d.params[i].id)
                    continue;
                auto& p = out.params[i];
                p.value = juce::jlimit (d.params[i].min, d.params[i].max, finite (child["value"], d.params[i].def));
                for (int s = 0; s < numSources; ++s)
                    p.mod[(size_t) s] = juce::jlimit (-1.0f, 1.0f, finite (readSource (child, s), 0.0f));
                const auto e = child.getChildWithName ("ENV");
                if (e.isValid())
                {
                    p.env.range = juce::jlimit (0.0f, 1.0f, finite (e.getProperty ("range", e.getProperty ("depth", 1.0f)), 1.0f));
                    p.env.on = e.getProperty ("on", true);
                    for (auto q : e)
                        p.env.points.push_back ({ juce::jmax (0.0f, finite (q["ms"], 0.0f)),
                                                  juce::jlimit (-1.0f, 1.0f, finite (q["offset"], 0.0f)),
                                                  juce::jlimit (-1.0f, 1.0f, finite (q.getProperty ("curve", 0.0f), 0.0f)) });
                    std::stable_sort (p.env.points.begin(), p.env.points.end(),
                                      [] (auto& a, auto& b) { return a.ms < b.ms; });
                }
            }
        }
        if (shape.size() >= 2)
        {
            std::stable_sort (shape.begin(), shape.end(), [] (auto& a, auto& b) { return a.x < b.x; });
            out.shape = std::move (shape);
        }
        return true;
    }

    static bool oldOutput (const juce::ValueTree& t, const Module&) { return t["type"].toString() == "output"; }

    // A version 1 Output block only stays, as a Control at the end, when it did something.
    static void finish (std::vector<Module>& effects, Module& output)
    {
        if (output.id != 0 && ! (output == Module::create (ModuleType::control, output.id)) && (int) effects.size() < maxModules)
            effects.push_back (std::move (output));
    }

    juce::ValueTree Patch::toTree() const
    {
        juce::ValueTree t ("PATCH");
        t.setProperty ("version", 2, nullptr);
        t.setProperty ("root", rootNote, nullptr);
        for (int i = 0; i < numMacros; ++i)
            t.setProperty ("macro" + juce::String (i + 1), macroNames[(size_t) i], nullptr);

        juce::ValueTree ct ("CHAOS");
        ct.setProperty ("pages", chaos.pages, nullptr);
        ct.setProperty ("rate", chaos.rate, nullptr);
        juce::String order;
        for (auto s : chaos.steps)
            order << juce::String::charToString ((juce::juce_wchar) ('1' + s));
        ct.setProperty ("steps", order, nullptr);
        for (int v = 0; v < Chaos::variants; ++v)
            for (int s = 0; s < Chaos::sources; ++s)
                ct.setProperty ("v" + juce::String (v + 1) + "_" + juce::String (s + 1), chaos.values[(size_t) v][(size_t) s], nullptr);
        t.appendChild (ct, nullptr);

        for (auto& l : layers)
        {
            juce::ValueTree lt ("LAYER");
            lt.setProperty ("mute", l.mute, nullptr);
            lt.setProperty ("solo", l.solo, nullptr);
            lt.setProperty ("volume", l.volume, nullptr);
            if (l.sample != nullptr)
            {
                lt.setProperty ("name", l.sample->name, nullptr);
                lt.setProperty ("path", l.sample->path, nullptr);
                if (l.sample->wave != Wave::none)
                {
                    lt.setProperty ("wave", (int) l.sample->wave, nullptr);
                    lt.setProperty ("ms", l.sample->lengthMs(), nullptr);
                }
                if (! l.sample->fileBytes.isEmpty())
                    lt.setProperty ("file", l.sample->fileBytes, nullptr);
            }
            else
                lt.setProperty ("path", l.missingFile, nullptr);
            lt.appendChild (moduleTree (l.source), nullptr);
            for (auto& m : l.effects)
                lt.appendChild (moduleTree (m), nullptr);
            t.appendChild (lt, nullptr);
        }

        juce::ValueTree sum ("SUM");
        for (auto& m : sumEffects)
            sum.appendChild (moduleTree (m), nullptr);
        t.appendChild (sum, nullptr);
        return t;
    }

    Patch Patch::fromTree (const juce::ValueTree& t)
    {
        Patch p;
        if (! t.getChildWithName ("CHAOS").isValid())   // from before there was any
            p.chaos = Chaos::random (juce::Random::getSystemRandom());
        p.rootNote = juce::jlimit (0, 127, (int) t.getProperty ("root", 60));
        for (int i = 0; i < numMacros; ++i)
            p.macroNames[(size_t) i] = t.getProperty ("macro" + juce::String (i + 1), p.macroNames[(size_t) i]).toString();

        for (auto child : t)
        {
            if (child.hasType ("CHAOS"))
            {
                auto& c = p.chaos;
                c.pages = juce::jlimit (1, Chaos::maxPages, (int) child["pages"]);
                c.rate = juce::jlimit (0, (int) Chaos::rates().size() - 1, (int) child["rate"]);
                const auto order = child["steps"].toString();
                for (int i = 0; i < std::min (order.length(), Chaos::maxSteps); ++i)
                    c.steps[(size_t) i] = (juce::uint8) juce::jlimit (0, Chaos::variants - 1, (int) (order[i] - '1'));
                for (int v = 0; v < Chaos::variants; ++v)
                    for (int s = 0; s < Chaos::sources; ++s)
                        c.values[(size_t) v][(size_t) s] = juce::jlimit (-1.0f, 1.0f, finite (child["v" + juce::String (v + 1) + "_" + juce::String (s + 1)], 0.0f));
            }

            if (child.hasType ("SUM"))
            {
                Module last;
                for (auto mt : child)
                {
                    Module m;
                    if (! readModule (mt, m, p.nextId))
                        continue;
                    if (oldOutput (mt, m))
                        last = std::move (m);
                    else if (m.type != ModuleType::sample && (int) p.sumEffects.size() < maxModules)
                        p.sumEffects.push_back (std::move (m));
                }
                finish (p.sumEffects, last);
            }

            if (! child.hasType ("LAYER") || (int) p.layers.size() >= maxLayers)
                continue;

            const auto path = child["path"].toString();
            SamplePtr sample;
            if (auto* bytes = child["file"].getBinaryData())
                sample = SampleData::fromMemory (*bytes, child["name"].toString(), path);
            if (const int wave = child["wave"]; wave > 0 && wave < numWaves)
                sample = SampleData::generate ((Wave) wave, finite (child["ms"], 1000.0f), p.rootNote);
            if (sample == nullptr && juce::File::isAbsolutePath (path))
            {
                juce::String error;
                sample = SampleData::fromFile (juce::File (path), error);
            }

            auto& l = p.addLayer (sample);
            if (sample == nullptr)
                l.missingFile = path;
            l.mute = child["mute"];
            l.solo = child["solo"];
            l.volume = juce::jlimit (-60.0f, 12.0f, finite (child.getProperty ("volume", 0.0f), 0.0f));
            Module last;
            for (auto mt : child)
            {
                Module m;
                if (! readModule (mt, m, p.nextId))
                    continue;
                if (m.type == ModuleType::sample)
                    l.source = std::move (m);
                else if (oldOutput (mt, m))
                    last = std::move (m);
                else if ((int) l.effects.size() < maxModules)
                    l.effects.push_back (std::move (m));
            }
            finish (l.effects, last);
        }
        return p;
    }
}
