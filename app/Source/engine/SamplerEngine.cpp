#include "SamplerEngine.h"

namespace pk
{
static float toneToHz (float tone, float mod, double sr) noexcept
{
    const float c = juce::jlimit (0.02f, 1.0f, tone * (1.0f - 0.8f * mod));   // mod wheel darkens, like the phone
    return juce::jmin ((float) (sr * 0.45), 120.0f * std::pow (150.0f, c));
}

void SamplerEngine::prepare (double sampleRate, int maxBlockSize)
{
    sr = sampleRate;
    mixBuf.setSize (1, juce::jmax (1, maxBlockSize));
    filter.setType (juce::dsp::StateVariableTPTFilterType::lowpass);
    filter.setResonance (0.7071f);
    filter.prepare ({ sampleRate, (juce::uint32) juce::jmax (1, maxBlockSize), 1 });
    cutoff.reset (sampleRate, 0.02);
    cutoff.setCurrentAndTargetValue (toneToHz (params.tone, mod, sr));
    filter.setCutoffFrequency (cutoff.getCurrentValue());
    allNotesOff (true);
}

int SamplerEngine::activeVoices() const noexcept
{
    int n = 0;
    for (auto& v : voices) n += v.active ? 1 : 0;
    return n;
}

void SamplerEngine::allNotesOff (bool hard) noexcept
{
    sustain = false;
    for (auto& v : voices)
    {
        if (! v.active) continue;
        if (hard) v.active = false;
        else startRelease (v, 0.02f);
    }
    if (hard) filter.reset();
}

void SamplerEngine::startRelease (Voice& v, float seconds) noexcept
{
    const float r = juce::jmax (0.01f, seconds);
    v.stage = 2; v.held = false; v.sustained = false;
    v.relCoef = (float) std::exp (-1.0 / ((r / 4.0) * sr));
    v.relLeft = (int) ((r * 1.8 + 0.05) * sr);
}

void SamplerEngine::noteOn (int note, int velocity) noexcept
{
    if (inst == nullptr || velocity <= 0) return;
    const int playNote = juce::jlimit (0, 127, note + 12 * params.octave);
    const Zone* z = inst->nearest (playNote);
    if (z == nullptr || z->audio.getNumSamples() < 8) return;

    for (auto& v : voices)                       // re-trigger: fade the old one quickly (phone does the same)
        if (v.active && v.note == note && v.stage != 2) startRelease (v, 0.02f);

    Voice* slot = nullptr;
    for (auto& v : voices) if (! v.active) { slot = &v; break; }
    if (slot == nullptr)                         // steal the oldest voice
    {
        slot = &voices[0];
        for (auto& v : voices) if (v.age < slot->age) slot = &v;
    }

    auto& v = *slot;
    v = Voice();
    v.active = true; v.held = true; v.note = note; v.zone = z; v.age = ++ageCounter;
    v.pos = 0;
    v.baseInc = std::pow (2.0, (playNote - z->key) / 12.0) * (z->sampleRate / sr);
    v.peak = std::pow ((float) velocity / 127.0f, 1.25f) * 0.9f;
    v.attackStep = v.peak / (float) juce::jmax (1.0, juce::jmax (0.001f, params.attack) * sr);
    v.env = 0; v.stage = 0;
}

void SamplerEngine::noteOff (int note) noexcept
{
    for (auto& v : voices)
        if (v.active && v.note == note && v.held && v.stage != 2)
        {
            if (sustain) { v.held = false; v.sustained = true; }
            else startRelease (v, params.release);
        }
}

void SamplerEngine::handle (const juce::MidiMessage& m) noexcept
{
    if (m.isNoteOn())                    noteOn (m.getNoteNumber(), m.getVelocity());
    else if (m.isNoteOff())              noteOff (m.getNoteNumber());
    else if (m.isSustainPedalOn())       sustain = true;
    else if (m.isSustainPedalOff())
    {
        sustain = false;
        for (auto& v : voices) if (v.active && v.sustained) startRelease (v, params.release);
    }
    else if (m.isPitchWheel())           bendSemis = (float) (m.getPitchWheelValue() - 8192) / 8192.0f * (float) params.bendRange;
    else if (m.isController() && m.getControllerNumber() == 1) mod = (float) m.getControllerValue() / 127.0f;
    else if (m.isAllNotesOff() || m.isAllSoundOff()) allNotesOff (m.isAllSoundOff());
}

void SamplerEngine::renderVoices (float* mix, int n) noexcept
{
    const double bendRatio = std::pow (2.0, bendSemis / 12.0);
    for (auto& v : voices)
    {
        if (! v.active) continue;
        const float* s = v.zone->audio.getReadPointer (0);
        const int last = v.zone->audio.getNumSamples() - 4;
        const double inc = v.baseInc * bendRatio;

        for (int i = 0; i < n; ++i)
        {
            const int idx = (int) v.pos;
            if (idx >= last) { v.active = false; break; }
            const float f = (float) (v.pos - idx);
            // 4-point, 3rd-order Hermite
            const float xm1 = idx > 0 ? s[idx - 1] : s[0], x0 = s[idx], x1 = s[idx + 1], x2 = s[idx + 2];
            const float c1 = 0.5f * (x1 - xm1), c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
            const float smp = ((c3 * f + c2) * f + c1) * f + x0;

            if (v.stage == 0) { v.env += v.attackStep; if (v.env >= v.peak) { v.env = v.peak; v.stage = 1; } }
            else if (v.stage == 2)
            {
                v.env *= v.relCoef;
                if (--v.relLeft <= 0 || v.env < 1.0e-5f) { v.active = false; break; }
            }
            mix[i] += smp * v.env;
            v.pos += inc;
        }
    }
}

void SamplerEngine::render (juce::AudioBuffer<float>& out, const juce::MidiBuffer& midi)
{
    const int total = out.getNumSamples();
    if (mixBuf.getNumSamples() < total) mixBuf.setSize (1, total, false, false, true);   // only if host exceeds prepare size
    mixBuf.clear (0, 0, total);
    float* mix = mixBuf.getWritePointer (0);

    int pos = 0;
    for (const auto meta : midi)
    {
        const int at = juce::jlimit (0, total, meta.samplePosition);
        if (at > pos) { renderVoices (mix + pos, at - pos); pos = at; }
        handle (meta.getMessage());
    }
    if (pos < total) renderVoices (mix + pos, total - pos);

    // tone filter (smoothed), then level. Mono source -> centre, -3 dB per side like a WebAudio panner at 0.
    cutoff.setTargetValue (toneToHz (params.tone, mod, sr));
    for (int i = 0; i < total; ++i)
    {
        if ((i & 15) == 0) filter.setCutoffFrequency (cutoff.getNextValue()); else cutoff.getNextValue();
        mix[i] = filter.processSample (0, mix[i]);
    }

    // FluidR3 recordings peak around -15..-23 dBFS; +12 dB makeup puts a single note near -9 dBFS and a
    // full-velocity 10-note chord around -4 dBFS, so it sits like other instruments in a DAW. Still linear: no limiter.
    const float g = params.volume * 0.7071f * 4.0f;
    for (int c = 0; c < out.getNumChannels(); ++c)
    {
        auto* d = out.getWritePointer (c);
        if (c < 2) for (int i = 0; i < total; ++i) d[i] = mix[i] * g;
        else juce::FloatVectorOperations::clear (d, total);
    }
}
} // namespace pk
