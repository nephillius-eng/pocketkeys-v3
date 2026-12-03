#pragma once
// PocketKeys core effects: used on instrument tracks, the master bus and the DJ FX units.
// Every effect is stereo, in place, allocation-free in render(), and leaves audio bit-exact at mix = 0.
#include "FxCommon.h"
#include <array>
#include <memory>

namespace pk::fx
{
// ---------------------------------------------------------------------------------------------
/** Bit depth and sample-rate reduction. bits 1..16 (fractional allowed), rate 0..1 (1 = full rate). */
class Bitcrusher final : public Effect
{
public:
    Param bits { 8.0f }, rate { 0.25f };
    const char* name() const noexcept override { return "Bitcrusher"; }
    void prepare (double s, int) override { sr = s; reset(); }
    void reset() noexcept override { phase = 1.0f; holdL = holdR = 0; }

protected:
    void render (float* L, float* R, int n, const Context&) noexcept override
    {
        bits.beginBlock (ramp); rate.beginBlock (ramp);
        for (int i = 0; i < n; ++i)
        {
            const float b = clampf (bits.next(), 1.0f, 16.0f), r = clampf (rate.next(), 0.005f, 1.0f), m = mix.next();
            const float levels = std::exp2 (b - 1.0f);   // 1 bit -> 1 level each side (+/-1)
            if (phase >= 1.0f)   // sample-and-hold: take a new sample every 1/rate input samples
            {
                phase -= std::floor (phase);
                holdL = clampf (std::round (L[i] * levels) / levels, -1.0f, 1.0f);
                holdR = clampf (std::round (R[i] * levels) / levels, -1.0f, 1.0f);
            }
            phase += r;
            L[i] = blend (L[i], holdL, m);
            R[i] = blend (R[i], holdR, m);
        }
    }

private:
    float phase = 1.0f, holdL = 0, holdR = 0;
};

// ---------------------------------------------------------------------------------------------
/** Soft saturation with level compensation. drive 0..1, tone 0..1 (post lowpass 1 kHz..20 kHz). */
class Saturator final : public Effect
{
public:
    Param drive { 0.5f }, tone { 1.0f };
    const char* name() const noexcept override { return "Saturator"; }
    void prepare (double s, int) override { sr = s; reset(); }
    void reset() noexcept override { lpL.z = lpR.z = 0; }

protected:
    void render (float* L, float* R, int n, const Context&) noexcept override
    {
        drive.beginBlock (ramp); tone.beginBlock (ramp);
        const float t = clampf (tone.get(), 0, 1);
        lpL.set ((float) sr, 1000.0f * std::pow (20.0f, t)); lpR.a = lpL.a;
        for (int i = 0; i < n; ++i)
        {
            const float d = 1.0f + 24.0f * clampf (drive.next(), 0, 1) * clampf (drive.current(), 0, 1), m = mix.next();
            const float comp = 1.0f / std::tanh (d);
            L[i] = blend (L[i], lpL.tick (std::tanh (L[i] * d) * comp), m);
            R[i] = blend (R[i], lpR.tick (std::tanh (R[i] * d) * comp), m);
        }
    }

private:
    OnePole lpL, lpR;
};

// ---------------------------------------------------------------------------------------------
/** One-knob DJ filter. amount -1..0 = lowpass sweep down, 0..1 = highpass sweep up. resonance 0..1. */
class DjFilter final : public Effect
{
public:
    Param amount { 0.0f }, resonance { 0.3f };
    const char* name() const noexcept override { return "Filter"; }
    void prepare (double s, int) override { sr = s; reset(); }
    void reset() noexcept override { fL.reset(); fR.reset(); }

protected:
    void render (float* L, float* R, int n, const Context&) noexcept override
    {
        amount.beginBlock (ramp); resonance.beginBlock (ramp);
        for (int i = 0; i < n; i += 16)
        {
            const int end = std::min (n, i + 16);
            float a = 0, q = 0;
            for (int k = i; k < end; ++k) { a = amount.next(); q = resonance.next(); }
            const float qv = 0.707f + 6.0f * clampf (q, 0, 1);
            const bool lp = a < 0;
            const float x = std::fabs (clampf (a, -1, 1));
            const float hz = lp ? 20000.0f * std::pow (60.0f / 20000.0f, x) : 20.0f * std::pow (8000.0f / 20.0f, x);
            fL.set ((float) sr, hz, qv); fR.set ((float) sr, hz, qv);
            for (int k = i; k < end; ++k)
            {
                const float m = mix.next();
                float bl, hl, br, hr;
                const float ll = fL.tick (L[k], bl, hl), lr = fR.tick (R[k], br, hr);
                // Near the centre the filter fades out so amount 0 is exactly transparent.
                const float w = m * clampf (x * 20.0f, 0, 1);
                L[k] = blend (L[k], lp ? ll : hl, w);
                R[k] = blend (R[k], lp ? lr : hr, w);
            }
        }
    }

private:
    Svf fL, fR;
};

// ---------------------------------------------------------------------------------------------
/** Tempo-synced echo with filtered feedback and optional ping-pong. division index: see beatsForDivision. */
class Echo final : public Effect
{
public:
    Param division { 4.0f }, feedback { 0.45f }, damp { 0.4f }, pingPong { 1.0f };
    const char* name() const noexcept override { return "Echo"; }
    void prepare (double s, int) override { sr = s; dl.prepare ((int) (s * 4.1)); dr.prepare ((int) (s * 4.1)); reset(); }
    void reset() noexcept override { dl.reset(); dr.reset(); lpL.z = lpR.z = 0; timeS = -1; }

protected:
    void render (float* L, float* R, int n, const Context& ctx) noexcept override
    {
        feedback.beginBlock (ramp); damp.beginBlock (ramp);
        const float target = clampf ((float) (beatsForDivision ((int) std::lround (division.get())) * 60.0 / std::max (20.0, ctx.bpm) * sr),
                                     1.0f, (float) dl.capacity() - 8.0f);
        if (timeS < 0) timeS = target;
        lpL.set ((float) sr, 18000.0f * std::pow (0.05f, clampf (damp.get(), 0, 1))); lpR.a = lpL.a;
        const bool pp = pingPong.get() > 0.5f;
        for (int i = 0; i < n; ++i)
        {
            timeS += (target - timeS) * 0.0005f;   // glide on tempo / division change (tape-style)
            const float fb = clampf (feedback.next(), 0, 0.95f), m = mix.next();
            const float yl = dl.read (timeS), yr = dr.read (timeS);
            const float inL = L[i], inR = R[i];
            if (pp) { dl.push (flush (lpL.tick (0.5f * (inL + inR) + yr * fb))); dr.push (flush (lpR.tick (yl * fb))); }
            else    { dl.push (flush (lpL.tick (inL + yl * fb)));               dr.push (flush (lpR.tick (inR + yr * fb))); }
            L[i] = inL + m * yl;   // echo is a send-style effect: dry stays at full level
            R[i] = inR + m * yr;
        }
    }

private:
    DelayLine dl, dr;
    OnePole lpL, lpR;
    float timeS = -1;
};

// ---------------------------------------------------------------------------------------------
/** Classic flanger: 0.3..8 ms modulated delay with feedback. rate in Hz, or synced when sync > 0.5. */
class Flanger final : public Effect
{
public:
    Param rate { 0.25f }, depth { 0.8f }, feedback { 0.6f }, sync { 0.0f }, division { 9.0f };
    const char* name() const noexcept override { return "Flanger"; }
    void prepare (double s, int) override { sr = s; dl.prepare ((int) (s * 0.02)); dr.prepare ((int) (s * 0.02)); reset(); }
    void reset() noexcept override { dl.reset(); dr.reset(); ph = 0; fbL = fbR = 0; }

protected:
    void render (float* L, float* R, int n, const Context& ctx) noexcept override
    {
        depth.beginBlock (ramp); feedback.beginBlock (ramp);
        const double hz = sync.get() > 0.5f ? ctx.bpm / 60.0 / beatsForDivision ((int) std::lround (division.get()))
                                            : (double) clampf (rate.get(), 0.01f, 10.0f);
        const float inc = (float) (hz / sr);
        const float minD = 0.0003f * (float) sr, maxD = 0.008f * (float) sr;
        for (int i = 0; i < n; ++i)
        {
            const float d = clampf (depth.next(), 0, 1), fb = clampf (feedback.next(), -0.95f, 0.95f), m = mix.next();
            ph += inc; if (ph >= 1) ph -= 1;
            const float lfoL = 0.5f - 0.5f * std::cos (kTwoPi * ph);
            const float lfoR = 0.5f - 0.5f * std::cos (kTwoPi * (ph + 0.25f));
            const float tl = minD + (maxD - minD) * d * lfoL, tr = minD + (maxD - minD) * d * lfoR;
            dl.push (flush (L[i] + fbL * fb)); dr.push (flush (R[i] + fbR * fb));
            fbL = dl.read (tl); fbR = dr.read (tr);
            L[i] = blend (L[i], 0.5f * (L[i] + fbL), m);
            R[i] = blend (R[i], 0.5f * (R[i] + fbR), m);
        }
    }

private:
    DelayLine dl, dr;
    float ph = 0, fbL = 0, fbR = 0;
};

// ---------------------------------------------------------------------------------------------
/** Stereo chorus: three modulated voices per side. */
class Chorus final : public Effect
{
public:
    Param rate { 0.6f }, depth { 0.5f };
    const char* name() const noexcept override { return "Chorus"; }
    void prepare (double s, int) override { sr = s; dl.prepare ((int) (s * 0.05)); dr.prepare ((int) (s * 0.05)); reset(); }
    void reset() noexcept override { dl.reset(); dr.reset(); ph = 0; }

protected:
    void render (float* L, float* R, int n, const Context&) noexcept override
    {
        depth.beginBlock (ramp);
        const float inc = clampf (rate.get(), 0.02f, 5.0f) / (float) sr, base = 0.012f * (float) sr;
        for (int i = 0; i < n; ++i)
        {
            const float d = clampf (depth.next(), 0, 1) * 0.006f * (float) sr, m = mix.next();
            ph += inc; if (ph >= 1) ph -= 1;
            dl.push (L[i]); dr.push (R[i]);
            float wl = 0, wr = 0;
            for (int v = 0; v < 3; ++v)
            {
                const float o = (float) v / 3.0f;
                wl += dl.read (base + d * (0.5f + 0.5f * std::sin (kTwoPi * (ph + o))));
                wr += dr.read (base + d * (0.5f + 0.5f * std::sin (kTwoPi * (ph + o + 0.5f))));
            }
            L[i] = blend (L[i], 0.5f * L[i] + 0.25f * wl, m);
            R[i] = blend (R[i], 0.5f * R[i] + 0.25f * wr, m);
        }
    }

private:
    DelayLine dl, dr;
    float ph = 0;
};

// ---------------------------------------------------------------------------------------------
/** 6-stage phaser, LFO sweeps 150 Hz..5 kHz exponentially, stereo quadrature. */
class Phaser final : public Effect
{
public:
    Param rate { 0.3f }, depth { 0.9f }, feedback { 0.5f }, sync { 0.0f }, division { 8.0f };
    const char* name() const noexcept override { return "Phaser"; }
    void prepare (double s, int) override { sr = s; reset(); }
    void reset() noexcept override { zl.fill (0); zr.fill (0); ph = 0; fbL = fbR = 0; }

protected:
    void render (float* L, float* R, int n, const Context& ctx) noexcept override
    {
        depth.beginBlock (ramp); feedback.beginBlock (ramp);
        const double hz = sync.get() > 0.5f ? ctx.bpm / 60.0 / beatsForDivision ((int) std::lround (division.get()))
                                            : (double) clampf (rate.get(), 0.01f, 10.0f);
        const float inc = (float) (hz / sr);
        for (int i = 0; i < n; ++i)
        {
            const float d = clampf (depth.next(), 0, 1), fb = clampf (feedback.next(), 0, 0.9f), m = mix.next();
            ph += inc; if (ph >= 1) ph -= 1;
            const float cl = coef (0.5f - 0.5f * std::cos (kTwoPi * ph), d), cr = coef (0.5f - 0.5f * std::cos (kTwoPi * (ph + 0.25f)), d);
            fbL = stages (zl, L[i] + fbL * fb, cl);
            fbR = stages (zr, R[i] + fbR * fb, cr);
            L[i] = blend (L[i], 0.5f * (L[i] + fbL), m);
            R[i] = blend (R[i], 0.5f * (R[i] + fbR), m);
        }
    }

private:
    float coef (float lfo, float d) const noexcept
    {
        const float hz = 150.0f * std::pow (5000.0f / 150.0f, lfo * d);
        const float t = std::tan (kPi * hz / (float) sr);
        return (t - 1.0f) / (t + 1.0f);
    }
    static float stages (std::array<float, 6>& z, float x, float a) noexcept
    {
        for (auto& s : z) { const float y = a * x + s; s = flush (x - a * y); x = y; }
        return x;
    }
    std::array<float, 6> zl {}, zr {};
    float ph = 0, fbL = 0, fbR = 0;
};

// ---------------------------------------------------------------------------------------------
/** Algorithmic reverb: 8-line feedback delay network with Householder mixing, damping and pre-delay.
    size 0..1, decay 0..1 (about 0.3 s .. 12 s RT60), damp 0..1, predelay 0..1 (0..120 ms). */
class Reverb final : public Effect
{
public:
    Param size { 0.6f }, decay { 0.55f }, damp { 0.45f }, predelay { 0.15f };
    Reverb() { mix.set (0.3f); mix.snap(); }
    const char* name() const noexcept override { return "Reverb"; }
    void prepare (double s, int) override
    {
        sr = s;
        for (auto& d : lines) d.prepare ((int) (s * 0.25));
        pre.prepare ((int) (s * 0.13));
        for (auto& d : diffL) d.prepare ((int) (s * 0.02));
        reset();
    }
    void reset() noexcept override
    {
        for (auto& d : lines) d.reset();
        for (auto& d : diffL) d.reset();
        pre.reset();
        for (auto& f : lp) f.z = 0;
    }

protected:
    void render (float* L, float* R, int n, const Context&) noexcept override
    {
        static const float lens[8] = { 0.0297f, 0.0371f, 0.0411f, 0.0437f, 0.0533f, 0.0617f, 0.0683f, 0.0757f };
        static const float ap[4] = { 0.0047f, 0.0036f, 0.0127f, 0.0093f };
        const float sz = 0.35f + 0.65f * clampf (size.get(), 0, 1);
        const float rt60 = 0.3f * std::pow (40.0f, clampf (decay.get(), 0, 1));
        float len[8], g[8];
        for (int k = 0; k < 8; ++k)
        {
            len[k] = lens[k] * sz * (float) sr;
            g[k] = std::pow (10.0f, -3.0f * (len[k] / (float) sr) / rt60);
        }
        const float dampHz = 16000.0f * std::pow (0.08f, clampf (damp.get(), 0, 1));
        for (auto& f : lp) f.set ((float) sr, dampHz);
        const float preS = 1.0f + clampf (predelay.get(), 0, 1) * 0.12f * (float) sr;
        for (int i = 0; i < n; ++i)
        {
            const float m = mix.next();
            pre.push (0.5f * (L[i] + R[i]));
            float x = pre.read (preS);
            // input diffusion: 4 allpasses
            for (int a = 0; a < 4; ++a)
            {
                const float dly = diffL[a].read (ap[a] * (float) sr), y = -0.6f * x + dly;
                diffL[a].push (flush (x + 0.6f * y));
                x = y;
            }
            float o[8], sum = 0;
            for (int k = 0; k < 8; ++k) { o[k] = lines[k].read (len[k]); sum += o[k]; }
            const float hh = sum * (2.0f / 8.0f);
            for (int k = 0; k < 8; ++k)
                lines[k].push (flush (lp[k].tick ((o[k] - hh) * g[k] + (k < 4 ? x : -x) * 0.35f)));
            const float wl = (o[0] - o[2] + o[4] - o[6]) * 0.5f, wr = (o[1] - o[3] + o[5] - o[7]) * 0.5f;
            L[i] = L[i] + m * wl;   // send-style: dry kept, wet added
            R[i] = R[i] + m * wr;
        }
    }

private:
    std::array<DelayLine, 8> lines;
    std::array<DelayLine, 4> diffL;
    std::array<OnePole, 8> lp;
    DelayLine pre;
};

// ---------------------------------------------------------------------------------------------
/** Tempo-locked trance gate. division sets the gate length; depth 0..1; shape 0 = hard, 1 = smooth. */
class Gater final : public Effect
{
public:
    Param division { 1.0f }, depth { 1.0f }, shape { 0.3f };
    const char* name() const noexcept override { return "Gater"; }
    void prepare (double s, int) override { sr = s; reset(); }
    void reset() noexcept override { env = 1; }

protected:
    void render (float* L, float* R, int n, const Context& ctx) noexcept override
    {
        const double beats = beatsForDivision ((int) std::lround (division.get()));
        const double bps = ctx.bpm / 60.0 / sr;
        const float sh = clampf (shape.get(), 0, 1), dp = clampf (depth.get(), 0, 1);
        const float coefS = std::exp (-1.0f / ((0.0005f + 0.01f * sh) * (float) sr));
        for (int i = 0; i < n; ++i)
        {
            const double pos = ctx.beatPos + (double) i * bps;
            const double cyc = pos / beats - std::floor (pos / beats);
            const float target = cyc < 0.5 ? 1.0f : 1.0f - dp;
            env = target + coefS * (env - target);
            const float m = mix.next();
            L[i] = blend (L[i], L[i] * env, m);
            R[i] = blend (R[i], R[i] * env, m);
        }
    }

private:
    float env = 1;
};

// ---------------------------------------------------------------------------------------------
/** Beat roll / stutter: while engaged, repeats the last `division` of audio. Crossfades at the loop seam. */
class Roll final : public Effect
{
public:
    Param division { 2.0f };
    std::atomic<bool> engaged { false };
    const char* name() const noexcept override { return "Roll"; }
    void prepare (double s, int) override
    {
        sr = s;
        bufL.assign ((size_t) (s * 4.5), 0); bufR.assign (bufL.size(), 0);
        reset();
    }
    void reset() noexcept override { w = 0; looping = false; std::fill (bufL.begin(), bufL.end(), 0.0f); std::fill (bufR.begin(), bufR.end(), 0.0f); }

protected:
    void render (float* L, float* R, int n, const Context& ctx) noexcept override
    {
        const int cap = (int) bufL.size();
        const bool on = engaged.load();
        if (on && ! looping)
        {
            looping = true;
            len = std::clamp ((int) (beatsForDivision ((int) std::lround (division.get())) * 60.0 / std::max (20.0, ctx.bpm) * sr), 64, cap - 1);
            start = (w - len + cap) % cap;
            rp = 0;
        }
        if (! on) looping = false;
        const int fade = std::min (64, len / 4);
        for (int i = 0; i < n; ++i)
        {
            const float m = mix.next();
            if (! looping)
            {
                bufL[(size_t) w] = L[i]; bufR[(size_t) w] = R[i]; w = (w + 1) % cap;
                continue;
            }
            const int idx = (start + rp) % cap;
            float g = 1.0f;
            if (rp < fade) g = (float) rp / (float) fade;
            else if (rp > len - fade) g = (float) (len - rp) / (float) fade;
            L[i] = blend (L[i], bufL[(size_t) idx] * g, m);
            R[i] = blend (R[i], bufR[(size_t) idx] * g, m);
            if (++rp >= len) rp = 0;
        }
    }

private:
    std::vector<float> bufL, bufR;
    int w = 0, start = 0, len = 1, rp = 0;
    bool looping = false;
};

// ---------------------------------------------------------------------------------------------
/** Turntable brake / tape stop. When engaged, playback of the captured stream slows to a stop over
    `time` beats (division index). Released: returns to the live signal with a short fade. */
class Brake final : public Effect
{
public:
    Param division { 6.0f };
    std::atomic<bool> engaged { false };
    const char* name() const noexcept override { return "Brake"; }
    void prepare (double s, int) override { sr = s; dl.prepare ((int) (s * 8)); dr.prepare ((int) (s * 8)); reset(); }
    void reset() noexcept override { dl.reset(); dr.reset(); braking = false; lag = 0; speed = 1; fadeIn = 1; }

protected:
    void render (float* L, float* R, int n, const Context& ctx) noexcept override
    {
        const bool on = engaged.load();
        if (on && ! braking) { braking = true; lag = 0; speed = 1; }
        if (! on && braking) { braking = false; fadeIn = 0; }
        const float dur = (float) (beatsForDivision ((int) std::lround (division.get())) * 60.0 / std::max (20.0, ctx.bpm) * sr);
        const float dec = 1.0f / std::max (64.0f, dur);
        for (int i = 0; i < n; ++i)
        {
            const float m = mix.next();
            dl.push (L[i]); dr.push (R[i]);
            if (braking)
            {
                speed = std::max (0.0f, speed - dec);
                lag += 1.0f - speed;   // read head falls behind the write head
                lag = std::min (lag, (float) dl.capacity() - 8.0f);
                const float g = speed;   // level falls with speed, like a platter stopping
                L[i] = blend (L[i], dl.read (1.0f + lag) * g, m);
                R[i] = blend (R[i], dr.read (1.0f + lag) * g, m);
            }
            else if (fadeIn < 1.0f)
            {
                fadeIn = std::min (1.0f, fadeIn + 1.0f / (0.01f * (float) sr));
                L[i] *= fadeIn; R[i] *= fadeIn;
            }
        }
    }

private:
    DelayLine dl, dr;
    bool braking = false;
    float lag = 0, speed = 1, fadeIn = 1;
};

// ---------------------------------------------------------------------------------------------
/** Feed-forward compressor / limiter on the stereo link. threshold dB, ratio, attack/release ms, makeup dB. */
class Compressor final : public Effect
{
public:
    Param threshold { -12.0f }, ratio { 4.0f }, attackMs { 5.0f }, releaseMs { 120.0f }, makeup { 0.0f };
    const char* name() const noexcept override { return "Compressor"; }
    void prepare (double s, int) override { sr = s; reset(); }
    void reset() noexcept override { envDb = -120; }
    float gainReductionDb() const noexcept { return grDb.load(); }

protected:
    void render (float* L, float* R, int n, const Context&) noexcept override
    {
        const float th = threshold.get(), ra = std::max (1.0f, ratio.get()), mk = std::pow (10.0f, makeup.get() / 20.0f);
        const float at = std::exp (-1.0f / (std::max (0.05f, attackMs.get()) * 0.001f * (float) sr));
        const float rl = std::exp (-1.0f / (std::max (1.0f, releaseMs.get()) * 0.001f * (float) sr));
        float maxGr = 0;
        for (int i = 0; i < n; ++i)
        {
            const float m = mix.next();
            const float pk = std::max (std::fabs (L[i]), std::fabs (R[i]));
            const float db = 20.0f * std::log10 (std::max (pk, 1.0e-6f));
            envDb = db > envDb ? db + at * (envDb - db) : db + rl * (envDb - db);
            const float over = envDb - th, grd = over > 0 ? over * (1.0f - 1.0f / ra) : 0.0f;
            maxGr = std::max (maxGr, grd);
            const float gain = std::pow (10.0f, -grd / 20.0f) * mk;
            L[i] = blend (L[i], L[i] * gain, m);
            R[i] = blend (R[i], R[i] * gain, m);
        }
        grDb.store (maxGr);
    }

private:
    float envDb = -120;
    std::atomic<float> grDb { 0 };
};

// ---------------------------------------------------------------------------------------------
/** Look-ahead brickwall limiter for the master bus. Ceiling in dBFS. Adds `lookahead` samples latency. */
class Limiter final : public Effect
{
public:
    Param ceilingDb { -0.3f }, releaseMs { 80.0f };
    const char* name() const noexcept override { return "Limiter"; }
    void prepare (double s, int) override
    {
        sr = s; look = std::max (8, (int) (s * 0.0015));
        dl.prepare (look + 4); dr.prepare (look + 4); peakHold.assign ((size_t) look, 0); reset();
    }
    void reset() noexcept override { dl.reset(); dr.reset(); g = 1; std::fill (peakHold.begin(), peakHold.end(), 0.0f); ph = 0; }
    int latencySamples() const noexcept { return look; }

protected:
    void render (float* L, float* R, int n, const Context&) noexcept override
    {
        const float ceil = std::pow (10.0f, ceilingDb.get() / 20.0f);
        const float rl = std::exp (-1.0f / (std::max (1.0f, releaseMs.get()) * 0.001f * (float) sr));
        const float at = std::exp (-1.0f / (float) look);
        for (int i = 0; i < n; ++i)
        {
            const float m = mix.next();
            peakHold[(size_t) ph] = std::max (std::fabs (L[i]), std::fabs (R[i]));
            ph = (ph + 1) % look;
            float pk = 0;
            for (float v : peakHold) pk = std::max (pk, v);   // look is ~72 samples: cheap enough
            const float want = pk > ceil ? ceil / pk : 1.0f;
            g = want < g ? want + at * (g - want) : want + rl * (g - want);
            g = std::min (g, 1.0f);
            dl.push (L[i]); dr.push (R[i]);
            const float xl = dl.tap (look + 1), xr = dr.tap (look + 1);   // input delayed by exactly `look` samples
            L[i] = blend (xl, clampf (xl * g, -ceil, ceil), m);
            R[i] = blend (xr, clampf (xr * g, -ceil, ceil), m);
        }
    }

private:
    DelayLine dl, dr;
    std::vector<float> peakHold;
    int look = 64, ph = 0;
    float g = 1;
};

/** Every effect type, for menus and presets. Index order is stable (saved in projects). */
enum class Type { Bitcrusher, Saturator, Filter, Echo, Flanger, Chorus, Phaser, Reverb, Gater, Roll, Brake, Compressor, Limiter, Count };

inline std::unique_ptr<Effect> create (Type t)
{
    switch (t)
    {
        case Type::Bitcrusher: return std::make_unique<Bitcrusher>();
        case Type::Saturator:  return std::make_unique<Saturator>();
        case Type::Filter:     return std::make_unique<DjFilter>();
        case Type::Echo:       return std::make_unique<Echo>();
        case Type::Flanger:    return std::make_unique<Flanger>();
        case Type::Chorus:     return std::make_unique<Chorus>();
        case Type::Phaser:     return std::make_unique<Phaser>();
        case Type::Reverb:     return std::make_unique<Reverb>();
        case Type::Gater:      return std::make_unique<Gater>();
        case Type::Roll:       return std::make_unique<Roll>();
        case Type::Brake:      return std::make_unique<Brake>();
        case Type::Compressor: return std::make_unique<Compressor>();
        case Type::Limiter:    return std::make_unique<Limiter>();
        default:               return nullptr;
    }
}
} // namespace pk::fx
