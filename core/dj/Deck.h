#pragma once
// PocketKeys core: DJ deck. Plain C++17. A Track is decoded on a background thread, then handed to the deck
// with an atomic pointer swap; the audio thread never allocates or frees.
#include "../fx/Effects.h"
#include <memory>
#include <string>

namespace pk::dj
{
using fx::clampf;

struct Track
{
    std::vector<float> L, R;
    double sampleRate = 44100;
    float bpm = 0;            // 0 = unknown
    double firstBeat = 0;     // seconds
    std::vector<float> peaks; // one value per 1/100 s for the waveform
    std::string name;
    double seconds() const { return L.empty() ? 0 : (double) L.size() / sampleRate; }
};

/** Estimates tempo (70..180 BPM) from an onset-strength autocorrelation. Runs off the audio thread. */
inline void analyse (Track& t)
{
    const size_t hop = (size_t) (t.sampleRate / 100);   // 10 ms frames
    const size_t frames = t.L.size() / hop;
    t.peaks.assign (frames, 0);
    std::vector<float> onset (frames, 0);
    float prev = 0;
    for (size_t f = 0; f < frames; ++f)
    {
        float e = 0, pk = 0;
        for (size_t i = f * hop; i < (f + 1) * hop; ++i) { const float s = 0.5f * (t.L[i] + t.R[i]); e += s * s; pk = std::max (pk, std::fabs (s)); }
        t.peaks[f] = pk;
        const float le = std::log1p (1000.0f * e / (float) hop);
        onset[f] = std::max (0.0f, le - prev); prev = le;
    }
    // analyse up to 90 s from 10% into the track
    const size_t a = frames / 10, b = std::min (frames, a + 9000);
    double best = 0; int bestLag = 0;
    for (int lag = 33; lag <= 86; ++lag)   // 180..70 BPM at 100 frames/s
    {
        double s = 0;
        for (size_t i = a; i + (size_t) lag < b; ++i) s += (double) onset[i] * onset[i + (size_t) lag];
        if (s > best) { best = s; bestLag = lag; }
    }
    if (bestLag > 0)
    {
        // refine with parabolic interpolation, prefer 85..170 range
        auto score = [&] (int lag) { double s = 0; for (size_t i = a; i + (size_t) lag < b; ++i) s += (double) onset[i] * onset[i + (size_t) lag]; return s; };
        const double l = score (bestLag - 1), c = best, r = score (bestLag + 1), den = l - 2 * c + r;
        const double off = den != 0 ? 0.5 * (l - r) / den : 0;
        double bpm = 6000.0 / (bestLag + off);
        while (bpm < 85) bpm *= 2; while (bpm > 175) bpm /= 2;
        t.bpm = (float) bpm;
        // first beat: strongest onset phase
        const double period = 6000.0 / bpm; double bestPh = 0, bestS = -1;
        for (int ph = 0; ph < (int) period; ++ph) { double s = 0; for (double x = (double) a + ph; x < (double) b; x += period) s += onset[(size_t) x]; if (s > bestS) { bestS = s; bestPh = ph; } }
        t.firstBeat = std::fmod ((double) a + bestPh, period) / 100.0;
    }
}

class Deck
{
public:
    enum FxSlot { FxEcho, FxReverb, FxFlanger, FxPhaser, FxCrush, FxGate, FxRoll, FxBrake, FxCount };
    static const char* fxName (int i) { static const char* n[] = { "Echo", "Reverb", "Flanger", "Phaser", "Crush", "Gate", "Roll", "Brake" }; return n[i % FxCount]; }

    Deck()
    {
        fxs[FxEcho] = std::make_unique<fx::Echo>(); fxs[FxReverb] = std::make_unique<fx::Reverb>();
        fxs[FxFlanger] = std::make_unique<fx::Flanger>(); fxs[FxPhaser] = std::make_unique<fx::Phaser>();
        fxs[FxCrush] = std::make_unique<fx::Bitcrusher>(); fxs[FxGate] = std::make_unique<fx::Gater>();
        fxs[FxRoll] = std::make_unique<fx::Roll>(); fxs[FxBrake] = std::make_unique<fx::Brake>();
        for (auto& f : fxs) { f->mix.set (0); f->mix.snap(); }
    }
    void prepare (double sampleRate, int block)
    {
        sr = sampleRate; filter.prepare (sampleRate, block); filter.mix.set (1); filter.mix.snap();
        for (auto& f : fxs) f->prepare (sampleRate, block);
        tmpL.assign ((size_t) block * 4, 0); tmpR.assign ((size_t) block * 4, 0);
    }

    // ---- control (UI thread; all plain atomics) ----
    std::atomic<Track*> track { nullptr };
    std::atomic<bool> playing { false };
    std::atomic<double> pos { 0 };              // seconds
    std::atomic<float> pitch { 0 };             // -0.16..+0.16
    std::atomic<float> nudge { 0 };
    std::atomic<float> volume { 0.9f }, eqLo { 0 }, eqMid { 0 }, eqHi { 0 };   // eq -1..+1 (kill .. +6 dB)
    std::atomic<int> fxSlot { 0 };
    std::atomic<float> fxAmount { 0 }, fxParam { 0.5f };
    std::atomic<double> cuePoint { 0 };
    std::array<std::atomic<double>, 8> hot {};
    std::atomic<double> loopA { -1 }, loopB { -1 };
    std::atomic<float> level { 0 };
    std::atomic<int> pendingSeek { 0 }; std::atomic<double> seekTo { 0 };

    Deck (const Deck&) = delete;
    float rate() const noexcept { return 1.0f + pitch.load() + nudge.load(); }
    float effectiveBpm() const noexcept { auto* t = track.load(); return t && t->bpm > 0 ? t->bpm * rate() : 0; }
    void seek (double s) noexcept { seekTo = s; pendingSeek = 1; }
    void setFilter (float a) noexcept { filter.amount.set (a); }
    double beatSeconds() const noexcept { auto* t = track.load(); return 60.0 / (t && t->bpm > 0 ? t->bpm : 120.0); }
    /** Snap a time to the beat grid (quantize). */
    double quantize (double s) const noexcept
    {
        auto* t = track.load(); if (! t || t->bpm <= 0) return s;
        const double b = beatSeconds(); return t->firstBeat + std::round ((s - t->firstBeat) / b) * b;
    }
    void setLoopBeats (double beats) noexcept
    {
        if (beats <= 0) { loopA = -1; loopB = -1; return; }
        const double a = quantize (pos.load()) ; loopA = a; loopB = a + beats * beatSeconds();
    }
    void syncTo (const Deck& other) noexcept
    {
        auto* t = track.load(); const float ob = other.effectiveBpm(); if (! t || t->bpm <= 0 || ob <= 0) return;
        pitch = clampf (ob / t->bpm - 1.0f, -0.5f, 0.5f);
        // phase: align beat position
        auto* o = other.track.load(); if (! o || o->bpm <= 0) return;
        const double ob1 = 60.0 / o->bpm, myb = beatSeconds();
        const double ofrac = std::fmod ((other.pos.load() - o->firstBeat) / ob1, 1.0), mfrac = std::fmod ((pos.load() - t->firstBeat) / myb, 1.0);
        double d = ofrac - mfrac; if (d > 0.5) d -= 1; if (d < -0.5) d += 1;
        seek (pos.load() + d * myb);
    }

    // ---- audio thread ----
    /** Renders the deck into L/R (overwrites). bpmOut: tempo used by beat FX. */
    void render (float* L, float* R, int n) noexcept
    {
        Track* t = track.load();
        if (pendingSeek.exchange (0)) pos = std::max (0.0, seekTo.load());
        double p = pos.load();
        if (! t || ! playing.load() || t->L.empty())
        {
            std::fill (L, L + n, 0.0f); std::fill (R, R + n, 0.0f);
        }
        else
        {
            const double inc = rate() * t->sampleRate / sr; double fpos = p * t->sampleRate;
            const double la = loopA.load() * t->sampleRate, lb = loopB.load() * t->sampleRate;
            const size_t N = t->L.size();
            for (int i = 0; i < n; ++i)
            {
                if (lb > la && la >= 0 && fpos >= lb) fpos = la + (fpos - lb);
                const size_t i0 = (size_t) fpos; const float fr = (float) (fpos - (double) i0);
                if (i0 + 3 >= N) { L[i] = R[i] = 0; playing = false; continue; }
                L[i] = herm (t->L.data(), i0, fr); R[i] = herm (t->R.data(), i0, fr);
                fpos += inc;
            }
            p = fpos / t->sampleRate;
        }
        pos = p;
        // EQ: 3-band split with SVFs (250 Hz / 2.5 kHz), gains -inf..+6 dB
        const float gl = eqGain (eqLo), gm = eqGain (eqMid), gh = eqGain (eqHi);
        lowL.set ((float) sr, 250, 0.707f); lowR.set ((float) sr, 250, 0.707f); highL.set ((float) sr, 2500, 0.707f); highR.set ((float) sr, 2500, 0.707f);
        const float vol = volume.load(); float pk = 0;
        for (int i = 0; i < n; ++i)
        {
            float b, h, b2, h2;
            const float lo = lowL.tick (L[i], b, h), hiL = (highL.tick (L[i], b2, h2), h2);
            const float loR = lowR.tick (R[i], b, h), hiR = (highR.tick (R[i], b2, h2), h2);
            L[i] = (gl * lo + gm * (L[i] - lo - hiL) + gh * hiL) * vol;
            R[i] = (gl * loR + gm * (R[i] - loR - hiR) + gh * hiR) * vol;
            pk = std::max (pk, std::fabs (L[i]));
        }
        level = std::max (pk, level.load() * 0.9f);
        // filter + FX unit
        fx::Context c; c.bpm = std::max (60.0f, effectiveBpm() > 0 ? effectiveBpm() : 120.0f);
        if (t && t->bpm > 0) c.beatPos = (p - t->firstBeat) / (60.0 / t->bpm);
        filter.process (L, R, n, c);
        const int slot = std::clamp (fxSlot.load(), 0, FxCount - 1); const float amt = fxAmount.load(), par = clampf (fxParam.load(), 0, 1);
        for (int k = 0; k < FxCount; ++k) fxs[(size_t) k]->mix.set (k == slot ? amt : 0.0f);
        applyParam (slot, par, amt > 0.02f);
        for (auto& f : fxs) f->process (L, R, n, c);
    }

private:
    static float herm (const float* x, size_t i, float f) noexcept
    {
        const float xm1 = x[i > 0 ? i - 1 : 0], x0 = x[i], x1 = x[i + 1], x2 = x[i + 2];
        const float c1 = 0.5f * (x1 - xm1), c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
        return ((c3 * f + c2) * f + c1) * f + x0;
    }
    static float eqGain (float v) noexcept { return v >= 0 ? 1.0f + v : (v <= -0.98f ? 0.0f : std::pow (10.0f, v * 1.5f)); }
    /** The XY pad's Y axis drives each effect's most musical parameter. */
    void applyParam (int slot, float p, bool active) noexcept
    {
        const float div = (float) std::lround (p * 8.0f);   // division index 0..8
        switch (slot)
        {
            case FxEcho:    static_cast<fx::Echo&> (*fxs[0]).division.set (std::clamp (div, 2.0f, 8.0f)); break;
            case FxReverb:  static_cast<fx::Reverb&> (*fxs[1]).decay.set (0.2f + 0.8f * p); break;
            case FxFlanger: static_cast<fx::Flanger&> (*fxs[2]).feedback.set (0.2f + 0.75f * p); break;
            case FxPhaser:  static_cast<fx::Phaser&> (*fxs[3]).rate.set (0.05f + 4.0f * p * p); break;
            case FxCrush:   static_cast<fx::Bitcrusher&> (*fxs[4]).bits.set (16.0f - 14.0f * p); static_cast<fx::Bitcrusher&> (*fxs[4]).rate.set (1.0f - 0.9f * p); break;
            case FxGate:    static_cast<fx::Gater&> (*fxs[5]).division.set (std::clamp (5.0f - div, 0.0f, 4.0f)); break;
            case FxRoll:    { auto& r = static_cast<fx::Roll&> (*fxs[6]); r.division.set (std::clamp (5.0f - div, 0.0f, 6.0f)); r.engaged = active; break; }
            case FxBrake:   { auto& b = static_cast<fx::Brake&> (*fxs[7]); b.division.set (std::clamp (3.0f + div, 4.0f, 9.0f)); b.engaged = active; break; }
            default: break;
        }
        if (slot != FxRoll) static_cast<fx::Roll&> (*fxs[6]).engaged = false;
        if (slot != FxBrake) static_cast<fx::Brake&> (*fxs[7]).engaged = false;
    }

    double sr = 48000;
    fx::DjFilter filter;
    std::array<std::unique_ptr<fx::Effect>, FxCount> fxs;
    fx::Svf lowL, lowR, highL, highR;
    std::vector<float> tmpL, tmpR;
};
} // namespace pk::dj
