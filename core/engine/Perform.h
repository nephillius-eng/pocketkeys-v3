#pragma once
// PocketKeys core: performance tools between the keys and the sound / MIDI out:
// scale lock, chord mode (one key = a diatonic chord), arpeggiator synced to tempo.
#include <algorithm>
#include <array>
#include <cstdint>

namespace pk::engine
{
struct Scale { const char* name; int steps[12]; int count; };

inline const std::array<Scale, 9>& scales()
{
    static const std::array<Scale, 9> s { {
        { "Chromatic",   { 0,1,2,3,4,5,6,7,8,9,10,11 }, 12 },
        { "Major",       { 0,2,4,5,7,9,11 }, 7 },
        { "Minor",       { 0,2,3,5,7,8,10 }, 7 },
        { "Dorian",      { 0,2,3,5,7,9,10 }, 7 },
        { "Mixolydian",  { 0,2,4,5,7,9,10 }, 7 },
        { "Harm. Minor", { 0,2,3,5,7,8,11 }, 7 },
        { "Pent. Major", { 0,2,4,7,9 }, 5 },
        { "Pent. Minor", { 0,3,5,7,10 }, 5 },
        { "Blues",       { 0,3,5,6,7,10 }, 6 },
    } };
    return s;
}
inline const char* noteName (int pc) noexcept { static const char* n[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" }; return n[((pc % 12) + 12) % 12]; }

/** Converts one played key into the notes that should sound, and runs the arpeggiator.
    The caller feeds key presses in and receives note on/off events through `emit`. Audio thread only. */
class Perform
{
public:
    int root = 0, scale = 0;          // scale 0 = chromatic = off
    int chord = 0;                    // 0 off, 1 triad, 2 seventh, 3 power (root+5th+oct)
    int arpMode = 0;                  // 0 off, 1 up, 2 down, 3 up-down, 4 random, 5 as played
    int arpRate = 2;                  // 0 1/4, 1 1/8, 2 1/16, 3 1/32, 4 1/8T, 5 1/16T
    int arpOctaves = 1; float arpGate = 0.6f; bool latch = false;

    /** Snap a note to the nearest scale degree (downwards on ties). */
    int snap (int note) const noexcept
    {
        const auto& sc = scales()[(size_t) std::clamp (scale, 0, 8)]; if (sc.count == 12) return note;
        for (int d = 0; d < 12; ++d)
            for (int sgn : { -1, 1 })
            {
                const int n = note + sgn * d, pc = ((n - root) % 12 + 12) % 12;
                for (int i = 0; i < sc.count; ++i) if (sc.steps[i] == pc) return n;
            }
        return note;
    }
    /** Fills out[] with the notes for one key, returns count. */
    int expand (int key, int* out) const noexcept
    {
        const int n0 = snap (key);
        if (chord == 0) { out[0] = n0; return 1; }
        if (chord == 3) { out[0] = n0; out[1] = n0 + 7; out[2] = n0 + 12; return 3; }
        const auto& sc = scales()[(size_t) std::clamp (scale, 0, 8)];
        const Scale& use = sc.count == 12 ? scales()[1] : sc;   // chromatic -> major chords
        // find the degree of n0 in the scale, then stack thirds within the scale
        const int pc = ((n0 - root) % 12 + 12) % 12; int deg = 0;
        for (int i = 0; i < use.count; ++i) if (use.steps[i] == pc) deg = i;
        const int voices = chord == 2 ? 4 : 3; int c = 0;
        for (int k = 0; k < voices; ++k)
        {
            const int d = deg + 2 * k, oct = d / use.count;
            out[c++] = n0 - use.steps[deg] + use.steps[d % use.count] + 12 * oct;
        }
        return c;
    }

    template <typename Emit> void keyDown (int key, float vel, Emit&& emit) noexcept
    {
        int notes[4]; const int c = expand (key, notes);
        if (arpMode == 0) { for (int i = 0; i < c; ++i) emit (notes[i], vel); held[(size_t) (key & 127)] = (uint8_t) c; return; }
        if (latch && heldKeys == 0) clearArp (emit);
        ++heldKeys;
        for (int i = 0; i < c && arpN < 32; ++i) { arp[(size_t) arpN] = notes[i]; order[(size_t) arpN] = seq++; ++arpN; }
        arpVel = vel; if (arpN == c) { phase = 1.0; step = -1; }   // first note fires immediately
    }
    template <typename Emit> void keyUp (int key, Emit&& emit) noexcept
    {
        int notes[4]; const int c = expand (key, notes);
        if (arpMode == 0) { for (int i = 0; i < c; ++i) emit (notes[i], 0.0f); return; }
        heldKeys = std::max (0, heldKeys - 1);
        if (latch) return;
        for (int i = 0; i < c; ++i)
            for (int k = 0; k < arpN; ++k) if (arp[(size_t) k] == notes[i]) { for (int m = k; m < arpN - 1; ++m) { arp[(size_t) m] = arp[(size_t) m + 1]; order[(size_t) m] = order[(size_t) m + 1]; } --arpN; break; }
        if (arpN == 0 && sounding >= 0) { emit (sounding, 0.0f); sounding = -1; }
    }
    template <typename Emit> void clearArp (Emit&& emit) noexcept { if (sounding >= 0) emit (sounding, 0.0f); sounding = -1; arpN = 0; }

    /** Advance the arpeggiator by n samples. */
    template <typename Emit> void tick (int n, double sampleRate, double bpm, Emit&& emit) noexcept
    {
        if (arpMode == 0 || arpN == 0) { if (sounding >= 0 && arpMode != 0) { emit (sounding, 0.0f); sounding = -1; } return; }
        static const double perBeat[] = { 1, 2, 4, 8, 3, 6 };
        const double stepsPerSample = bpm / 60.0 * perBeat[std::clamp (arpRate, 0, 5)] / sampleRate;
        for (int i = 0; i < n; ++i)
        {
            phase += stepsPerSample;
            if (sounding >= 0 && phase >= arpGate && ! gateClosed) { emit (sounding, 0.0f); sounding = -1; gateClosed = true; }
            if (phase >= 1.0)
            {
                phase -= std::floor (phase); gateClosed = false;
                if (sounding >= 0) emit (sounding, 0.0f);
                sounding = pickNext(); emit (sounding, arpVel);
            }
        }
    }

private:
    int pickNext() noexcept
    {
        int sorted[32]; for (int i = 0; i < arpN; ++i) sorted[i] = arp[(size_t) i];
        if (arpMode != 5) std::sort (sorted, sorted + arpN);
        const int total = arpN * std::max (1, arpOctaves);
        auto at = [&] (int idx) { return sorted[idx % arpN] + 12 * (idx / arpN); };
        switch (arpMode)
        {
            case 2: step = (step - 1 + total * 4) % total; return at (step);
            case 3: { const int cyc = std::max (1, 2 * total - 2); step = (step + 1) % cyc; return at (step < total ? step : cyc - step); }
            case 4: rnd = rnd * 1103515245u + 12345u; return at ((int) ((rnd >> 16) % (uint32_t) total));
            default: step = (step + 1) % total; return at (step);
        }
    }
    std::array<int, 32> arp {}, order {}; int arpN = 0, heldKeys = 0, step = -1, sounding = -1, seq = 0;
    std::array<uint8_t, 128> held {};
    double phase = 0; bool gateClosed = false; float arpVel = 0.8f; uint32_t rnd = 7;
};
} // namespace pk::engine
