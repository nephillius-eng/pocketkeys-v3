#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>
#include "SampleBank.h"

namespace pk
{
struct EngineParams
{
    float attack = 0.002f;    // seconds  (phone slot default)
    float release = 0.35f;    // seconds
    float tone = 1.0f;        // 0..1 -> lowpass 120 Hz .. 18 kHz, same curve as the phone
    float volume = 0.85f;     // 0..1
    int octave = 0;           // -3..3
    int bendRange = 2;        // semitones
};

/** Polyphonic sample player. Voice maths mirror the phone's WebAudio sampler
    (nearest zone, equal-tempered resample, (vel/127)^1.25 * 0.9 peak, exponential release with tau = R/4),
    but with 4-point Hermite interpolation instead of the browser's linear resampling.
    No allocation, locks or I/O in render(). */
class SamplerEngine
{
public:
    static constexpr int maxVoices = 32;

    void prepare (double sampleRate, int maxBlockSize);
    void setInstrument (const Instrument* i) noexcept   { inst = i; }
    const Instrument* instrument() const noexcept       { return inst; }
    void setParams (const EngineParams& p) noexcept     { params = p; }
    void render (juce::AudioBuffer<float>& out, const juce::MidiBuffer& midi);
    void allNotesOff (bool hard) noexcept;
    int activeVoices() const noexcept;

private:
    struct Voice
    {
        bool active = false, held = false, sustained = false;
        int note = -1, stage = 0;            // 0 attack, 1 hold, 2 release
        const Zone* zone = nullptr;
        double pos = 0, baseInc = 1;
        float env = 0, peak = 0, attackStep = 0, relCoef = 0;
        int relLeft = 0;
        juce::uint32 age = 0;
    };

    void handle (const juce::MidiMessage& m) noexcept;
    void noteOn (int note, int velocity) noexcept;
    void noteOff (int note) noexcept;
    void startRelease (Voice& v, float seconds) noexcept;
    void renderVoices (float* mix, int numSamples) noexcept;

    Voice voices[maxVoices];
    double sr = 44100.0;
    EngineParams params;
    const Instrument* inst = nullptr;
    bool sustain = false;
    float bendSemis = 0, mod = 0;
    juce::uint32 ageCounter = 0;
    juce::AudioBuffer<float> mixBuf;
    juce::dsp::StateVariableTPTFilter<float> filter;
    juce::SmoothedValue<float> cutoff;
};
} // namespace pk
