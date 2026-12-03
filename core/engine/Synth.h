#pragma once
// PocketKeys core: virtual-analog polysynth and synthesized drum kit. Plain C++17, allocation-free render.
#include "../fx/FxCommon.h"
#include <array>
#include <cstring>

namespace pk::engine
{
using fx::clampf; using fx::kTwoPi; using fx::kPi;

inline float midiHz (float note) noexcept { return 440.0f * std::exp2 ((note - 69.0f) / 12.0f); }

/** PolyBLEP residual for band-limited saw/square. */
inline float polyBlep (float t, float dt) noexcept
{
    if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
    if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
    return 0.0f;
}

struct Adsr
{
    float a = 0.005f, d = 0.3f, s = 0.7f, r = 0.3f;   // seconds / level
};

struct SynthPatch
{
    const char* name = "Init";
    int wave1 = 0, wave2 = 0;            // 0 saw, 1 square, 2 triangle, 3 sine
    float mix2 = 0.5f, detune = 0.08f;   // osc2 level, detune in semitones
    int semi2 = 0;                       // osc2 transpose
    float sub = 0.0f, noise = 0.0f;
    float cutoff = 0.6f, reso = 0.2f, envAmt = 0.4f, keyTrack = 0.5f;   // cutoff 0..1 -> 30 Hz..18 kHz
    Adsr amp, fenv { 0.002f, 0.4f, 0.2f, 0.3f };
    float lfoRate = 4.0f, lfoToPitch = 0.0f, lfoToCutoff = 0.0f;
    float glide = 0.0f;                  // seconds (mono only)
    bool mono = false;
    float level = 0.7f;
};

inline const std::array<SynthPatch, 12>& synthPresets()
{
    static const std::array<SynthPatch, 12> p = [] {
        std::array<SynthPatch, 12> a {};
        auto mk = [] (const char* n) { SynthPatch s; s.name = n; return s; };
        a[0] = mk ("Super Saw");   a[0].detune = 0.18f; a[0].cutoff = 0.75f; a[0].amp = { 0.01f, 0.3f, 0.8f, 0.4f }; a[0].envAmt = 0.2f;
        a[1] = mk ("Sub Bass");    a[1].wave1 = 1; a[1].wave2 = 3; a[1].semi2 = -12; a[1].sub = 0.6f; a[1].cutoff = 0.32f; a[1].reso = 0.15f; a[1].envAmt = 0.35f; a[1].amp = { 0.003f, 0.2f, 0.9f, 0.12f }; a[1].fenv = { 0.001f, 0.25f, 0.1f, 0.1f }; a[1].mono = true; a[1].glide = 0.04f;
        a[2] = mk ("Acid Line");   a[2].wave1 = 0; a[2].mix2 = 0; a[2].cutoff = 0.25f; a[2].reso = 0.8f; a[2].envAmt = 0.7f; a[2].amp = { 0.002f, 0.2f, 0.8f, 0.08f }; a[2].fenv = { 0.001f, 0.18f, 0.0f, 0.1f }; a[2].mono = true; a[2].glide = 0.06f;
        a[3] = mk ("Warm Pad");    a[3].wave2 = 2; a[3].detune = 0.12f; a[3].cutoff = 0.45f; a[3].envAmt = 0.15f; a[3].amp = { 0.6f, 1.0f, 0.85f, 1.4f }; a[3].fenv = { 0.8f, 1.5f, 0.5f, 1.2f }; a[3].lfoRate = 0.3f; a[3].lfoToCutoff = 0.15f;
        a[4] = mk ("Pluck");       a[4].wave1 = 1; a[4].wave2 = 0; a[4].cutoff = 0.3f; a[4].envAmt = 0.6f; a[4].amp = { 0.001f, 0.35f, 0.0f, 0.3f }; a[4].fenv = { 0.001f, 0.2f, 0.0f, 0.2f };
        a[5] = mk ("Square Lead"); a[5].wave1 = 1; a[5].wave2 = 1; a[5].detune = 0.05f; a[5].cutoff = 0.65f; a[5].reso = 0.3f; a[5].lfoRate = 5.5f; a[5].lfoToPitch = 0.12f; a[5].mono = true; a[5].glide = 0.05f; a[5].amp = { 0.005f, 0.2f, 0.85f, 0.2f };
        a[6] = mk ("Soft Keys");   a[6].wave1 = 2; a[6].wave2 = 3; a[6].semi2 = 12; a[6].mix2 = 0.35f; a[6].cutoff = 0.55f; a[6].envAmt = 0.25f; a[6].amp = { 0.003f, 1.2f, 0.25f, 0.5f };
        a[7] = mk ("Brass Stab");  a[7].detune = 0.1f; a[7].cutoff = 0.35f; a[7].envAmt = 0.55f; a[7].fenv = { 0.06f, 0.3f, 0.4f, 0.2f }; a[7].amp = { 0.03f, 0.3f, 0.7f, 0.2f };
        a[8] = mk ("Reese");       a[8].detune = 0.25f; a[8].semi2 = 0; a[8].cutoff = 0.35f; a[8].reso = 0.3f; a[8].lfoRate = 0.2f; a[8].lfoToCutoff = 0.2f; a[8].mono = true; a[8].amp = { 0.01f, 0.2f, 1.0f, 0.2f };
        a[9] = mk ("Chime");       a[9].wave1 = 3; a[9].wave2 = 3; a[9].semi2 = 19; a[9].mix2 = 0.4f; a[9].cutoff = 0.9f; a[9].amp = { 0.001f, 1.5f, 0.0f, 1.2f };
        a[10] = mk ("Noise Sweep"); a[10].mix2 = 0; a[10].noise = 0.8f; a[10].cutoff = 0.2f; a[10].reso = 0.6f; a[10].envAmt = 0.6f; a[10].fenv = { 1.5f, 2.0f, 0.5f, 1.5f }; a[10].amp = { 0.5f, 1.0f, 0.8f, 1.5f };
        a[11] = mk ("Hoover");     a[11].detune = 0.3f; a[11].semi2 = -12; a[11].sub = 0.3f; a[11].cutoff = 0.6f; a[11].lfoRate = 6.0f; a[11].lfoToPitch = 0.3f; a[11].glide = 0.12f; a[11].mono = true;
        return a;
    }();
    return p;
}

/** 16-voice virtual-analog synth: 2 oscillators + sub + noise, resonant SVF with envelope, amp ADSR, LFO. */
class Synth
{
public:
    static constexpr int kVoices = 16;
    void prepare (double sampleRate) { sr = (float) sampleRate; for (auto& v : voices) v = {}; }
    void setPatch (const SynthPatch& p) noexcept { patch = p; }
    const SynthPatch& getPatch() const noexcept { return patch; }
    void setBend (float semis) noexcept { bend = semis; }
    void setMod (float m) noexcept { modWheel = m; }

    void noteOn (int note, float vel) noexcept
    {
        if (patch.mono)
        {
            Voice& v = voices[0];
            const bool legato = v.active && v.gate;
            v.target = (float) note;
            if (! legato || patch.glide <= 0) v.pitch = (float) note;
            v.note = note; v.vel = vel; v.gate = true;
            if (! legato) { v.active = true; v.ampStage = v.fStage = 0; }
            stack[(size_t) (stackN = std::min (stackN + 1, 15)) - 1] = note;
            return;
        }
        Voice* pick = nullptr;
        for (auto& v : voices) if (v.active && v.note == note) { pick = &v; break; }
        if (! pick) for (auto& v : voices) if (! v.active) { pick = &v; break; }
        if (! pick) { pick = &voices[0]; for (auto& v : voices) if (v.age < pick->age) pick = &v; }
        const float keepEnv = pick->active ? pick->amp : 0.0f;
        *pick = {};
        pick->active = true; pick->gate = true; pick->note = note; pick->vel = vel; pick->age = ++ageCounter;
        pick->pitch = pick->target = (float) note; pick->amp = keepEnv;   // no click when stealing
        pick->seed = 22222u + (uint32_t) note * 977u + ageCounter;
    }
    void noteOff (int note) noexcept
    {
        if (patch.mono)
        {
            int w = 0; for (int i = 0; i < stackN; ++i) if (stack[(size_t) i] != note) stack[(size_t) w++] = stack[(size_t) i];
            stackN = w;
            Voice& v = voices[0];
            if (stackN > 0) { v.target = (float) stack[(size_t) stackN - 1]; v.note = stack[(size_t) stackN - 1]; if (patch.glide <= 0) v.pitch = v.target; }
            else if (v.note == note || true) v.gate = false;
            return;
        }
        for (auto& v : voices) if (v.active && v.note == note) v.gate = false;
    }
    void allOff() noexcept { for (auto& v : voices) v.gate = false; stackN = 0; }
    void panic() noexcept { for (auto& v : voices) v = {}; stackN = 0; }

    /** Adds into L/R. */
    void render (float* L, float* R, int n) noexcept
    {
        const auto& P = patch;
        const float glideCoef = P.glide > 0 ? std::exp (-1.0f / (P.glide * sr)) : 0.0f;
        for (auto& v : voices)
        {
            if (! v.active) continue;
            for (int i = 0; i < n; ++i)
            {
                // envelopes
                const float ampV = env (v.amp, v.ampStage, v.gate, P.amp);
                const float fV = env (v.fenv, v.fStage, v.gate, P.fenv);
                if (v.ampStage == 4) { v.active = false; break; }
                if (P.glide > 0) v.pitch = v.target + glideCoef * (v.pitch - v.target); else v.pitch = v.target;
                v.lfo += P.lfoRate / sr; if (v.lfo >= 1) v.lfo -= 1;
                const float lfo = std::sin (kTwoPi * v.lfo);
                const float pitch = v.pitch + bend + lfo * (P.lfoToPitch + modWheel * 0.4f);
                const float f1 = midiHz (pitch), f2 = midiHz (pitch + (float) P.semi2 + P.detune);
                const float dt1 = clampf (f1 / sr, 0, 0.45f), dt2 = clampf (f2 / sr, 0, 0.45f);
                v.p1 += dt1; if (v.p1 >= 1) v.p1 -= 1;
                v.p2 += dt2; if (v.p2 >= 1) v.p2 -= 1;
                v.ps += dt1 * 0.5f; if (v.ps >= 1) v.ps -= 1;
                float s = osc (P.wave1, v.p1, dt1, v.tri1) * (1.0f - 0.5f * P.mix2) + osc (P.wave2, v.p2, dt2, v.tri2) * P.mix2;
                s += P.sub * (v.ps < 0.5f ? 1.0f : -1.0f) * 0.6f;
                if (P.noise > 0) { v.seed = v.seed * 1664525u + 1013904223u; s += P.noise * ((float) (v.seed >> 9) / 4194304.0f - 1.0f); }
                // filter
                const float base = 30.0f * std::pow (600.0f, clampf (P.cutoff + lfo * P.lfoToCutoff - modWheel * 0.3f, 0, 1));
                const float kt = std::exp2 ((pitch - 60.0f) / 12.0f * P.keyTrack);
                const float fc = clampf (base * kt * std::exp2 (P.envAmt * 7.0f * fV), 20.0f, 0.45f * sr);
                if ((i & 7) == 0) v.filt.set (sr, fc, 0.6f + 9.0f * P.reso * P.reso);
                float band, high;
                const float y = v.filt.tick (s, band, high);
                const float out = y * ampV * (0.25f + 0.75f * v.vel) * P.level * 0.35f;
                L[i] += out; R[i] += out;
            }
        }
    }
    int activeVoices() const noexcept { int c = 0; for (auto& v : voices) c += v.active; return c; }

private:
    struct Voice
    {
        bool active = false, gate = false; int note = 0; float vel = 0, pitch = 60, target = 60;
        float p1 = 0, p2 = 0.37f, ps = 0, tri1 = 0, tri2 = 0, lfo = 0, amp = 0, fenv = 0;
        int ampStage = 0, fStage = 0; uint32_t age = 0, seed = 1; fx::Svf filt;
    };
    /** stage: 0 attack, 1 decay, 2 sustain, 3 release, 4 done. Linear attack, exponential decay/release. */
    float env (float& e, int& stage, bool gate, const Adsr& A) noexcept
    {
        if (! gate && stage < 3) stage = 3;
        switch (stage)
        {
            case 0: e += 1.0f / std::max (1.0f, A.a * sr); if (e >= 1) { e = 1; stage = 1; } break;
            case 1: e = A.s + (e - A.s) * std::exp (-4.0f / std::max (1.0f, A.d * sr)); if (e - A.s < 1e-4f) stage = 2; break;
            case 2: e = A.s; break;
            case 3: e *= std::exp (-5.0f / std::max (1.0f, A.r * sr)); if (e < 1e-4f) { e = 0; stage = 4; } break;
            default: break;
        }
        return e;
    }
    static float osc (int w, float p, float dt, float& tri) noexcept
    {
        switch (w)
        {
            case 0: return 2.0f * p - 1.0f - polyBlep (p, dt);
            case 1: { float q = p + 0.5f; if (q >= 1) q -= 1; return (p < 0.5f ? 1.0f : -1.0f) + polyBlep (p, dt) - polyBlep (q, dt); }
            case 2: { float q = p + 0.5f; if (q >= 1) q -= 1; const float sq = (p < 0.5f ? 1.0f : -1.0f) + polyBlep (p, dt) - polyBlep (q, dt);
                      tri = fx::flush (dt * sq * 4.0f + (1.0f - dt * 0.5f) * tri); return tri; }   // leaky-integrated square
            default: return std::sin (kTwoPi * p);
        }
    }
    std::array<Voice, kVoices> voices {};
    std::array<int, 16> stack {}; int stackN = 0;
    SynthPatch patch = synthPresets()[0];
    float sr = 48000, bend = 0, modWheel = 0;
    uint32_t ageCounter = 0;
};

// ------------------------------------------------------------------------------------------------
/** Synthesized drum kit, 8 voices: kick, snare, closed hat, open hat, clap, low tom, rim, cowbell. */
class Drums
{
public:
    static constexpr int kPads = 8;
    static const char* padName (int i) noexcept { static const char* n[] = { "Kick", "Snare", "Hat", "Open Hat", "Clap", "Tom", "Rim", "Bell" }; return n[i & 7]; }
    void prepare (double sampleRate) { sr = (float) sampleRate; for (auto& v : v_) v = {}; }
    void trigger (int pad, float vel) noexcept
    {
        pad &= 7; if (pad == 2) v_[3].on = false;   // closed hat chokes open hat
        auto& v = v_[(size_t) pad]; v = {}; v.on = true; v.vel = vel; v.seed = 12345u + (uint32_t) pad * 7919u;
    }
    void render (float* L, float* R, int n) noexcept
    {
        for (int k = 0; k < kPads; ++k)
        {
            auto& v = v_[(size_t) k]; if (! v.on) continue;
            for (int i = 0; i < n; ++i)
            {
                const float t = (float) v.t++ / sr; float s = 0;
                v.seed = v.seed * 1664525u + 1013904223u; const float nz = (float) (v.seed >> 9) / 4194304.0f - 1.0f;
                switch (k)
                {
                    case 0: { const float f = 48.0f + 140.0f * std::exp (-t * 28.0f); v.ph += f / sr; s = std::sin (kTwoPi * v.ph) * std::exp (-t * 5.5f) * 1.1f + 0.15f * std::exp (-t * 200.0f) * nz; if (t > 1.2f) v.on = false; break; }
                    case 1: { v.ph += 185.0f / sr; float b, h; const float hp = v.f.tick (nz, b, h); (void) hp;
                              s = 0.5f * std::sin (kTwoPi * v.ph) * std::exp (-t * 18.0f) + 0.7f * h * std::exp (-t * 13.0f); if (t > 0.6f) v.on = false; break; }
                    case 2: { float b, h; v.f.tick (nz, b, h); s = 0.55f * h * std::exp (-t * 55.0f); if (t > 0.2f) v.on = false; break; }
                    case 3: { float b, h; v.f.tick (nz, b, h); s = 0.45f * h * std::exp (-t * 6.0f); if (t > 1.0f) v.on = false; break; }
                    case 4: { float b, h; v.f.tick (nz, b, h); const float tt = std::fmod (t, 0.011f); const float burst = t < 0.033f ? std::exp (-tt * 300.0f) : std::exp (-(t - 0.033f) * 16.0f);
                              s = 0.9f * b * burst; if (t > 0.5f) v.on = false; break; }
                    case 5: { const float f = 95.0f + 60.0f * std::exp (-t * 20.0f); v.ph += f / sr; s = 0.8f * std::sin (kTwoPi * v.ph) * std::exp (-t * 7.0f); if (t > 0.9f) v.on = false; break; }
                    case 6: { v.ph += 1700.0f / sr; float b, h; v.f.tick (nz, b, h); s = (0.4f * std::sin (kTwoPi * v.ph) + 0.4f * b) * std::exp (-t * 60.0f); if (t > 0.1f) v.on = false; break; }
                    default: { v.ph += 540.0f / sr; v.ph2 += 800.0f / sr; const float sq = (std::fmod (v.ph, 1.0f) < 0.5f ? 1.f : -1.f) + (std::fmod (v.ph2, 1.0f) < 0.5f ? 1.f : -1.f);
                               float b, h; v.f.tick (sq, b, h); s = 0.3f * b * std::exp (-t * 9.0f); if (t > 0.6f) v.on = false; break; }
                }
                if (v.t == 1) { const float hz[] = { 0, 1800, 7000, 6500, 1200, 0, 2500, 800 }, q[] = { 1, 0.7f, 0.7f, 0.7f, 1.2f, 1, 2, 3 };
                                if (hz[k] > 0) v.f.set (sr, hz[k], q[k]); }
                const float o = s * (0.3f + 0.7f * v.vel) * level;
                L[i] += o; R[i] += o;
            }
        }
    }
    float level = 0.8f;

private:
    struct V { bool on = false; float vel = 0, ph = 0, ph2 = 0; int t = 0; uint32_t seed = 1; fx::Svf f; };
    std::array<V, kPads> v_ {};
    float sr = 48000;
};
} // namespace pk::engine
