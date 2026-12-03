// Offline tests for the core effects library. No JUCE, no audio device.
// Run: build/tests/PKFxTest   (exit code 0 = all passed). Writes tests/out/fx_*.wav for listening.
#include "../core/fx/Effects.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <random>
#include <string>

using namespace pk::fx;
static constexpr double SR = 48000.0;
static constexpr int BLOCK = 192;   // a typical low-latency Android burst
static int failures = 0, checks = 0;

static void check (bool ok, const std::string& name, const std::string& info = {})
{
    ++checks;
    if (! ok) ++failures;
    std::printf ("  %s  %s%s%s\n", ok ? "PASS" : "FAIL", name.c_str(), info.empty() ? "" : "  -- ", info.c_str());
}

struct Stereo { std::vector<float> l, r; explicit Stereo (size_t n = 0) : l (n, 0), r (n, 0) {} size_t size() const { return l.size(); } };

static void run (Effect& fx, Stereo& s, double bpm = 120.0)
{
    Context c; c.bpm = bpm;
    for (size_t i = 0; i < s.size(); i += BLOCK)
    {
        const int n = (int) std::min<size_t> (BLOCK, s.size() - i);
        c.beatPos = (double) i / SR * bpm / 60.0;
        fx.process (s.l.data() + i, s.r.data() + i, n, c);
    }
}

static Stereo sine (double hz, double secs, float amp = 0.5f)
{
    Stereo s ((size_t) (secs * SR));
    for (size_t i = 0; i < s.size(); ++i) s.l[i] = s.r[i] = amp * (float) std::sin (2 * M_PI * hz * (double) i / SR);
    return s;
}
static Stereo noise (double secs, float amp = 0.3f, unsigned seed = 7)
{
    std::mt19937 g (seed); std::uniform_real_distribution<float> d (-amp, amp);
    Stereo s ((size_t) (secs * SR));
    for (size_t i = 0; i < s.size(); ++i) { s.l[i] = d (g); s.r[i] = d (g); }
    return s;
}
static double rms (const std::vector<float>& v, size_t a = 0, size_t b = SIZE_MAX)
{
    b = std::min (b, v.size()); double e = 0; for (size_t i = a; i < b; ++i) e += (double) v[i] * v[i];
    return b > a ? std::sqrt (e / (double) (b - a)) : 0;
}
static double db (double x) { return 20 * std::log10 (std::max (x, 1e-12)); }
static bool finite (const Stereo& s) { for (size_t i = 0; i < s.size(); ++i) if (! std::isfinite (s.l[i]) || ! std::isfinite (s.r[i])) return false; return true; }
static float peak (const Stereo& s) { float p = 0; for (size_t i = 0; i < s.size(); ++i) p = std::max ({ p, std::fabs (s.l[i]), std::fabs (s.r[i]) }); return p; }

static void writeWav (const std::string& path, const Stereo& s)
{
    std::ofstream f (path, std::ios::binary); if (! f) return;
    auto u32 = [&] (uint32_t v) { f.write ((const char*) &v, 4); }; auto u16 = [&] (uint16_t v) { f.write ((const char*) &v, 2); };
    const uint32_t frames = (uint32_t) s.size();
    f.write ("RIFF", 4); u32 (36 + frames * 4); f.write ("WAVEfmt ", 8); u32 (16); u16 (1); u16 (2); u32 ((uint32_t) SR); u32 ((uint32_t) SR * 4); u16 (4); u16 (16);
    f.write ("data", 4); u32 (frames * 4);
    for (size_t i = 0; i < s.size(); ++i) { int16_t a = (int16_t) std::lround (std::clamp (s.l[i], -1.f, 1.f) * 32767), b = (int16_t) std::lround (std::clamp (s.r[i], -1.f, 1.f) * 32767); f.write ((const char*) &a, 2); f.write ((const char*) &b, 2); }
}

[[maybe_unused]] /** Goertzel magnitude of one frequency (for "is this tone still there" checks). */
static double tone (const std::vector<float>& v, double hz, size_t a, size_t b)
{
    const double w = 2 * M_PI * hz / SR, c = 2 * std::cos (w); double s1 = 0, s2 = 0;
    for (size_t i = a; i < b; ++i) { const double s0 = v[i] + c * s1 - s2; s2 = s1; s1 = s0; }
    return std::sqrt (s1 * s1 + s2 * s2 - c * s1 * s2) / (double) (b - a) * 2;
}

int main (int argc, char** argv)
{
    const std::string out = argc > 1 ? argv[1] : "tests/out";
    std::printf ("\nPocketKeys core FX tests (%d Hz, block %d)\n", (int) SR, BLOCK);

    // ---- generic contract for every effect ----
    for (int t = 0; t < (int) Type::Count; ++t)
    {
        auto fx = create ((Type) t); fx->prepare (SR, BLOCK);
        const std::string nm = fx->name();
        // 1. mix 0 = bit-exact pass-through
        { fx->mix.set (0); fx->mix.snap(); auto in = noise (0.5), s = in; run (*fx, s);
          check (std::memcmp (in.l.data(), s.l.data(), in.size() * 4) == 0 && std::memcmp (in.r.data(), s.r.data(), in.size() * 4) == 0, nm + ": mix 0 is bit-exact"); }
        // 2. loud noise at full mix stays finite and bounded
        { fx->reset(); fx->mix.set (1); fx->mix.snap(); auto s = noise (2.0, 0.9f); run (*fx, s);
          check (finite (s) && peak (s) < 8.0f, nm + ": stable on loud noise", "peak " + std::to_string (peak (s))); }
        // 3. silence after signal decays to zero (no denormal / DC hang), within 15 s for long reverbs
        { fx->reset(); auto s = noise (0.3); s.l.resize ((size_t) (SR * 15), 0); s.r.resize (s.l.size(), 0); run (*fx, s);
          const double tail = rms (s.l, s.size() - (size_t) SR / 2);
          check (tail < 1e-5, nm + ": decays to silence", "tail " + std::to_string (db (tail)) + " dB"); }
        // 4. parameters change without NaN even when jumped every block
        { fx->reset(); auto s = noise (1.0); Context c; std::mt19937 g (3); std::uniform_real_distribution<float> u (0, 1);
          for (size_t i = 0; i < s.size(); i += BLOCK) { fx->mix.set (u (g)); c.bpm = 60 + 140 * u (g); fx->process (s.l.data() + i, s.r.data() + i, BLOCK, c); }
          check (finite (s), nm + ": random mix/tempo jumps stay finite"); }
    }

    // ---- behaviour checks ----
    { Bitcrusher b; b.prepare (SR, BLOCK); b.bits.set (1); b.rate.set (1); b.bits.snap(); b.rate.snap();
      auto s = sine (440, 0.2); run (b, s); bool onlyTwo = true;
      for (size_t i = 0; i < s.size(); ++i) if (! (s.l[i] == 1.0f || s.l[i] == -1.0f || s.l[i] == 0.0f)) onlyTwo = false;
      check (onlyTwo, "Bitcrusher: 1 bit gives only -1 / 0 / +1");
      Bitcrusher b2; b2.prepare (SR, BLOCK); b2.bits.set (16); b2.rate.set (0.125f); b2.bits.snap(); b2.rate.snap();
      auto s2 = sine (440, 0.2); run (b2, s2); size_t changes = 0; for (size_t i = 1; i < s2.size(); ++i) changes += s2.l[i] != s2.l[i - 1];
      check (std::abs ((double) changes / s2.size() - 0.125) < 0.01, "Bitcrusher: rate 1/8 holds each sample for 8", std::to_string ((double) changes / s2.size()));
      writeWav (out + "/fx_bitcrusher.wav", s); }

    { DjFilter f; f.prepare (SR, BLOCK); f.amount.set (-0.75f); f.amount.snap();
      auto s = sine (8000, 0.5); run (f, s);
      const double att = db (rms (s.l, s.size() / 2) / (0.5 / std::sqrt (2)));
      check (att < -30, "Filter: lowpass at -0.75 cuts 8 kHz by > 30 dB", std::to_string (att) + " dB");
      DjFilter h; h.prepare (SR, BLOCK); h.amount.set (0.75f); h.amount.snap(); auto s2 = sine (60, 0.5); run (h, s2);
      const double att2 = db (rms (s2.l, s2.size() / 2) / (0.5 / std::sqrt (2)));
      check (att2 < -24, "Filter: highpass at +0.75 cuts 60 Hz by > 24 dB", std::to_string (att2) + " dB");
      DjFilter z; z.prepare (SR, BLOCK); z.amount.set (0); z.amount.snap(); auto in = noise (0.3), s3 = in; run (z, s3);
      check (std::memcmp (in.l.data(), s3.l.data(), in.size() * 4) == 0, "Filter: centre position is transparent"); }

    { Echo e; e.prepare (SR, BLOCK); e.division.set (4); e.feedback.set (0); e.feedback.snap(); e.damp.set (0); e.pingPong.set (0);
      Stereo s ((size_t) SR); s.l[100] = s.r[100] = 1.0f; run (e, s, 120.0);
      size_t at = 0; float best = 0; for (size_t i = 200; i < s.size(); ++i) if (std::fabs (s.l[i]) > best) { best = std::fabs (s.l[i]); at = i; }
      const size_t expect = 100 + (size_t) (0.5 * 60.0 / 120.0 * SR);   // 1/2 beat at 120 BPM = 250 ms
      check (std::abs ((long) at - (long) expect) <= 2, "Echo: 1/2-beat echo lands at 250 ms at 120 BPM", "sample " + std::to_string (at) + " vs " + std::to_string (expect));
      Echo e2; e2.prepare (SR, BLOCK); e2.feedback.set (0.5f); e2.feedback.snap(); e2.pingPong.set (1);
      Stereo s2 ((size_t) SR * 2); s2.l[0] = 1.0f; run (e2, s2);
      writeWav (out + "/fx_echo.wav", s2);
      float pr = 0; for (float v : s2.r) pr = std::max (pr, std::fabs (v));
      check (pr > 0.05f, "Echo: ping-pong reaches the right channel", "peak " + std::to_string (pr)); }

    { auto chk = [] (Effect& fx, const char* nm, double hz) {
        fx.prepare (SR, BLOCK); auto s = noise (2.0), dry = s; run (fx, s);
        double diff = 0; for (size_t i = 0; i < s.size(); ++i) diff += std::fabs (s.l[i] - dry.l[i]);
        check (diff / s.size() > 0.01, std::string (nm) + ": audibly changes the signal at full mix", std::to_string (diff / s.size()));
        (void) hz; };
      Flanger f; chk (f, "Flanger", 0); Phaser p; chk (p, "Phaser", 0); Chorus c; chk (c, "Chorus", 0); Saturator sa; chk (sa, "Saturator", 0); }

    { Flanger f; f.prepare (SR, BLOCK); auto s = noise (4.0); run (f, s); writeWav (out + "/fx_flanger.wav", s);
      Phaser p; p.prepare (SR, BLOCK); auto s2 = noise (4.0); run (p, s2); writeWav (out + "/fx_phaser.wav", s2); }

    { Reverb r; r.prepare (SR, BLOCK); r.mix.set (1); r.mix.snap(); r.decay.set (0.55f); r.predelay.set (0);
      Stereo s ((size_t) SR * 8); s.l[0] = s.r[0] = 1.0f; run (r, s);
      // RT60 estimate from the energy decay curve (Schroeder backward integration)
      std::vector<double> edc (s.size()); double acc = 0;
      for (size_t i = s.size(); i-- > 0;) { acc += (double) s.l[i] * s.l[i] + (double) s.r[i] * s.r[i]; edc[i] = acc; }
      size_t t5 = 0, t25 = 0; for (size_t i = 1; i < s.size(); ++i) { const double d = 10 * std::log10 (edc[i] / edc[1]); if (! t5 && d < -5) t5 = i; if (! t25 && d < -25) { t25 = i; break; } }
      const double rt60 = t25 > t5 ? (double) (t25 - t5) / SR * 3.0 : 0;
      const double want = 0.3 * std::pow (40.0, 0.55);
      check (rt60 > want * 0.6 && rt60 < want * 1.6, "Reverb: RT60 near setting", std::to_string (rt60) + " s vs " + std::to_string (want) + " s");
      check (rms (s.l) > 0 && std::fabs (rms (s.l) - rms (s.r)) / rms (s.l) < 0.5, "Reverb: wide stereo tail on both sides");
      auto v = sine (220, 0.3); v.l.resize ((size_t) SR * 3, 0); v.r.resize (v.l.size(), 0); Reverb r2; r2.prepare (SR, BLOCK); run (r2, v); writeWav (out + "/fx_reverb.wav", v); }

    { Gater g; g.prepare (SR, BLOCK); g.division.set (2); g.depth.set (1); g.shape.set (0);   // 1/4 beat gate at 120 BPM = 125 ms cycle
      auto s = sine (1000, 1.0); run (g, s, 120.0);
      const size_t cyc = (size_t) (0.25 * 0.5 * SR);
      const double on = rms (s.l, cyc / 8, cyc / 2 - cyc / 8), off = rms (s.l, cyc / 2 + cyc / 8, cyc - cyc / 8);
      check (db (off / on) < -40, "Gater: closed half is > 40 dB down", std::to_string (db (off / on)) + " dB");
      writeWav (out + "/fx_gater.wav", s); }

    { Roll r; r.prepare (SR, BLOCK); r.division.set (2);   // 1/4 beat = 125 ms at 120 BPM
      auto s = noise (1.0); Context c; c.bpm = 120; const size_t half = s.size() / 2;
      for (size_t i = 0; i < s.size(); i += BLOCK) { r.engaged = i >= half; r.process (s.l.data() + i, s.r.data() + i, BLOCK, c); }
      const size_t len = (size_t) (0.25 * 0.5 * SR); size_t eq = 0, tot = 0;
      for (size_t i = half + len + 200; i + len < s.size() && tot < 2000; ++i, ++tot) eq += std::fabs (s.l[i] - s.l[i + len]) < 1e-6f;
      check (eq > tot * 0.9, "Roll: engaged audio repeats every 1/4 beat", std::to_string (eq) + "/" + std::to_string (tot)); }

    { Brake b; b.prepare (SR, BLOCK); b.division.set (6);   // 1 beat stop
      auto s = sine (440, 2.0); Context c; c.bpm = 120; const size_t at = (size_t) SR / 2;
      for (size_t i = 0; i < s.size(); i += BLOCK) { b.engaged = i >= at; b.process (s.l.data() + i, s.r.data() + i, BLOCK, c); }
      const double tail = rms (s.l, at + (size_t) (0.6 * SR), at + (size_t) (0.9 * SR));
      check (tail < 1e-3, "Brake: stops to silence after 1 beat", std::to_string (db (tail)) + " dB");
      writeWav (out + "/fx_brake.wav", s); }

    { Compressor c; c.prepare (SR, BLOCK); c.threshold.set (-20); c.ratio.set (4); c.attackMs.set (1); c.releaseMs.set (50);
      auto s = sine (1000, 1.0, 1.0f); run (c, s);   // 0 dBFS in -> 20 dB over -> 15 dB reduction
      const double outDb = db (rms (s.l, s.size() / 2) * std::sqrt (2));
      check (std::fabs (outDb - (-15)) < 1.5, "Compressor: 4:1 above -20 dB gives -15 dB for a 0 dB sine", std::to_string (outDb) + " dB"); }

    { Limiter l; l.prepare (SR, BLOCK); l.ceilingDb.set (-1); auto s = noise (1.0, 1.0f);
      for (size_t i = 0; i < s.size(); ++i) { s.l[i] *= 2.5f; s.r[i] *= 2.5f; } run (l, s);
      check (peak (s) <= std::pow (10.0f, -1.0f / 20.0f) + 1e-6f, "Limiter: never exceeds the -1 dB ceiling", std::to_string (db (peak (s))) + " dB");
      l.reset(); auto q = sine (1000, 0.5, 0.25f); auto ref = q; run (l, q); const int lat = l.latencySamples();
      double err = 0; for (size_t i = (size_t) lat + 1000; i < q.size(); ++i) err = std::max (err, (double) std::fabs (q.l[i] - ref.l[i - (size_t) lat]));
      check (err < 1e-5, "Limiter: transparent below the ceiling", "max err " + std::to_string (err)); }

    // ---- CPU budget: a full DJ FX rack on a stereo stream ----
    {
        std::vector<std::unique_ptr<Effect>> rack;
        for (int t = 0; t < (int) Type::Count; ++t) { rack.push_back (create ((Type) t)); rack.back()->prepare (SR, BLOCK); rack.back()->mix.set (0.5f); }
        auto s = noise (10.0); Context c;
        const auto t0 = std::chrono::steady_clock::now();
        for (size_t i = 0; i < s.size(); i += BLOCK) for (auto& fx : rack) fx->process (s.l.data() + i, s.r.data() + i, BLOCK, c);
        const double secs = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
        const double load = secs / 10.0 * 100.0;
        check (load < 10.0, "CPU: all 13 effects at once use < 10 % of real time (this Mac)", std::to_string (load) + " %");
    }

    std::printf ("\n  %s (%d checks)\n\n", failures ? (std::to_string (failures) + " FAILED").c_str() : "ALL PASSED", checks);
    return failures ? 1 : 0;
}
