#pragma once
// PocketKeys core: shared building blocks for the effects library.
// Plain C++17, no JUCE dependency, so the same code runs in the Android app, the VST and the tests.
// Real-time rules: prepare() may allocate; process()/reset() never allocate, lock or do I/O.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace pk::fx
{
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;

inline float clampf (float v, float lo, float hi) noexcept { return std::min (hi, std::max (lo, v)); }

/** Flushes tiny values to zero so feedback paths never fall into denormals. */
inline float flush (float v) noexcept { return std::fabs (v) < 1.0e-15f ? 0.0f : v; }

/** Musical note lengths used by beat-synced effects, in beats (quarter notes). */
inline float beatsForDivision (int idx) noexcept
{
    static const float table[] = { 1.0f / 8, 1.0f / 6, 1.0f / 4, 1.0f / 3, 1.0f / 2, 3.0f / 4, 1.0f, 1.5f, 2.0f, 4.0f };
    return table[std::clamp (idx, 0, (int) (sizeof (table) / sizeof (table[0])) - 1)];
}

/** Host or deck tempo information handed to every effect each block. */
struct Context
{
    double bpm = 120.0;
    double beatPos = 0.0;   // position in beats at the start of the block (for phase-locked gates)
};

/** A parameter written by the UI thread (atomic) and ramped per sample on the audio thread. */
class Param
{
public:
    explicit Param (float initial = 0.0f) noexcept : target (initial), cur (initial) {}
    void set (float v) noexcept { target.store (v, std::memory_order_relaxed); }
    float get() const noexcept { return target.load (std::memory_order_relaxed); }
    void snap() noexcept { cur = get(); step = 0; left = 0; }
    /** Call once per block: start a linear ramp to the latest target over rampSamples. */
    void beginBlock (int rampSamples) noexcept
    {
        const float t = get();
        if (t == cur && left == 0) return;
        left = std::max (1, rampSamples);
        step = (t - cur) / (float) left;
    }
    float next() noexcept
    {
        if (left > 0) { cur += step; if (--left == 0) cur = get(); }
        return cur;
    }
    float current() const noexcept { return cur; }

private:
    std::atomic<float> target;
    float cur, step = 0;
    int left = 0;
};

/** Mono circular delay line with fractional (cubic Hermite) reads. */
class DelayLine
{
public:
    void prepare (int maxSamples)
    {
        int n = 1;
        while (n < maxSamples + 4) n <<= 1;
        buf.assign ((size_t) n, 0.0f);
        mask = n - 1;
        w = 0;
    }
    void reset() noexcept { std::fill (buf.begin(), buf.end(), 0.0f); w = 0; }
    void push (float x) noexcept { buf[(size_t) w] = x; w = (w + 1) & mask; }
    /** Sample written `d` samples ago (d >= 1 is the last pushed sample). */
    float tap (int d) const noexcept { return buf[(size_t) ((w - d) & mask)]; }
    float read (float delay) const noexcept
    {
        delay = std::max (1.0f, delay);
        const int i = (int) delay;
        const float f = delay - (float) i;
        const float xm1 = tap (i - 1 < 1 ? 1 : i - 1), x0 = tap (i), x1 = tap (i + 1), x2 = tap (i + 2);
        const float c1 = 0.5f * (x1 - xm1), c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2,
                    c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * f + c2) * f + c1) * f + x0;
    }
    int capacity() const noexcept { return mask + 1; }

private:
    std::vector<float> buf;
    int mask = 0, w = 0;
};

/** Topology-preserving-transform state variable filter (Zavalishin). Stable under fast modulation. */
class Svf
{
public:
    void reset() noexcept { ic1 = ic2 = 0; }
    void set (float sampleRate, float cutoffHz, float q) noexcept
    {
        cutoffHz = clampf (cutoffHz, 10.0f, 0.49f * sampleRate);
        g = std::tan (kPi * cutoffHz / sampleRate);
        k = 1.0f / std::max (0.05f, q);
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
    /** Returns lowpass; band and high are written to the out-params. */
    float tick (float x, float& band, float& high) noexcept
    {
        const float v3 = x - ic2;
        const float v1 = a1 * ic1 + a2 * v3;
        const float v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = flush (2 * v1 - ic1);
        ic2 = flush (2 * v2 - ic2);
        band = v1;
        high = x - k * v1 - v2;
        return v2;
    }

private:
    float g = 0, k = 1, a1 = 0, a2 = 0, a3 = 0, ic1 = 0, ic2 = 0;
};

/** One-pole lowpass used for damping and smoothing. */
struct OnePole
{
    float a = 0, z = 0;
    void set (float sampleRate, float hz) noexcept { a = std::exp (-kTwoPi * hz / sampleRate); }
    float tick (float x) noexcept { z = flush (x + a * (z - x)); return z; }
};

/** Base class for every effect. Stereo, in place. `mix` is dry/wet (0 = untouched input). */
class Effect
{
public:
    virtual ~Effect() = default;
    virtual const char* name() const noexcept = 0;
    virtual void prepare (double sampleRate, int maxBlock) = 0;
    virtual void reset() noexcept = 0;
    /** Processes n samples in place. Must not allocate. */
    void process (float* left, float* right, int n, const Context& ctx) noexcept
    {
        mix.beginBlock (ramp);
        if (mix.current() <= 0.0f && mix.get() <= 0.0f && ! alwaysRun()) { idleSamples += n; return; }
        render (left, right, n, ctx);
    }

    Param mix { 1.0f };

protected:
    /** Effects whose state must advance while bypassed (none today) can override. */
    virtual bool alwaysRun() const noexcept { return false; }
    virtual void render (float* left, float* right, int n, const Context& ctx) noexcept = 0;
    /** Linear dry/wet crossfade: exactly dry at mix 0 and exactly wet at mix 1. */
    static inline float blend (float dry, float wet, float m) noexcept { return dry * (1.0f - m) + wet * m; }

    double sr = 48000.0;
    int ramp = 256;
    std::int64_t idleSamples = 0;
};
} // namespace pk::fx
