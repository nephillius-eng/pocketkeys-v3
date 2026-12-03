// PocketKeys v3: native app. One C++ codebase for Android (Oboe / AAudio) and desktop.
// Modes: PLAY (synth / samples / drums with scale, chord, arp), CONTROL (FL Studio controller), DJ (2 decks + FX), SETUP.
#include <JuceHeader.h>
#include "fx/Effects.h"
#include "engine/Synth.h"
#include "engine/Perform.h"
#include "dj/Deck.h"
#include "engine/SampleBank.h"
#include "engine/SamplerEngine.h"
#include "MidiLink.h"

namespace pk
{
// =================================================================================================
// Look and feel. Design rules: text >= 14 dp, touch targets >= 48 dp, flat dark surfaces, one accent per job.
namespace ui
{
constexpr int kTouch = 48, kGap = 6;
constexpr float kText = 15.0f;
const juce::Colour bg (0xff0e0e0e), panel (0xff1a1a1a), raised (0xff242424), line (0xff303030),
                   ink (0xfff2f1ec), dim (0xff8f8e88), accent (0xffff5a1f), teal (0xff2fe3d3), deckB (0xffe9e9e5), warn (0xffff3b3b);
}

class Look : public juce::LookAndFeel_V4
{
public:
    Look()
    {
        setColour (juce::ResizableWindow::backgroundColourId, ui::bg);
        setColour (juce::TextButton::buttonColourId, ui::raised);
        setColour (juce::TextButton::buttonOnColourId, ui::accent);
        setColour (juce::TextButton::textColourOffId, ui::ink);
        setColour (juce::TextButton::textColourOnId, juce::Colours::black);
        setColour (juce::TextEditor::backgroundColourId, ui::raised);
        setColour (juce::TextEditor::textColourId, ui::ink);
        setColour (juce::TextEditor::outlineColourId, ui::line);
        setColour (juce::Label::textColourId, ui::ink);
    }
    void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour& base, bool over, bool down) override
    {
        auto r = b.getLocalBounds().toFloat().reduced (2.0f);
        auto c = b.getToggleState() ? b.findColour (juce::TextButton::buttonOnColourId) : base;
        if (down) c = c.brighter (0.25f); else if (over) c = c.brighter (0.06f);
        g.setColour (c); g.fillRoundedRectangle (r, 9.0f);
        g.setColour (b.getToggleState() ? c.brighter (0.3f) : ui::line); g.drawRoundedRectangle (r, 9.0f, 1.2f);
    }
    juce::Font getTextButtonFont (juce::TextButton&, int h) override { return juce::FontOptions (juce::jlimit (ui::kText, 20.0f, h * 0.36f), juce::Font::bold); }
    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float, juce::Slider::SliderStyle st, juce::Slider& s) override
    {
        const bool vert = st == juce::Slider::LinearVertical;
        auto r = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
        const auto col = s.findColour (juce::Slider::thumbColourId);
        g.setColour (ui::panel); g.fillRoundedRectangle (r, 8);
        g.setColour (ui::line); g.drawRoundedRectangle (r, 8, 1);
        if (vert)
        {
            auto fill = r.withTop (pos).reduced (5, 0); fill.removeFromBottom (5);
            g.setColour (col.withAlpha (0.35f)); g.fillRoundedRectangle (fill, 5);
            g.setColour (col); g.fillRoundedRectangle (juce::Rectangle<float> (r.getX() + 3, pos - 7, r.getWidth() - 6, 14), 5);
        }
        else
        {
            auto fill = r.withRight (pos).reduced (0, 5); fill.removeFromLeft (5);
            g.setColour (col.withAlpha (0.35f)); g.fillRoundedRectangle (fill, 5);
            g.setColour (col); g.fillRoundedRectangle (juce::Rectangle<float> (pos - 7, r.getY() + 3, 14, r.getHeight() - 6), 5);
        }
        if (s.getName().isNotEmpty())
        {
            g.setColour (ui::ink); g.setFont (juce::FontOptions (ui::kText - 1, juce::Font::bold));
            g.drawText (s.getName(), r.reduced (6, 4), vert ? juce::Justification::centredTop : juce::Justification::centredLeft);
        }
    }
    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider& s) override
    {
        auto r = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
        auto lab = r.removeFromBottom (18);
        const float d = juce::jmin (r.getWidth(), r.getHeight()) - 6; auto c = r.withSizeKeepingCentre (d, d);
        const auto col = s.findColour (juce::Slider::thumbColourId);
        juce::Path bgArc, arc; const float ang = a0 + pos * (a1 - a0), mid = (a0 + a1) * 0.5f;
        bgArc.addCentredArc (c.getCentreX(), c.getCentreY(), d / 2 - 3, d / 2 - 3, 0, a0, a1, true);
        const bool bip = s.getMinimum() < 0;
        arc.addCentredArc (c.getCentreX(), c.getCentreY(), d / 2 - 3, d / 2 - 3, 0, bip ? mid : a0, ang, true);
        g.setColour (ui::line); g.strokePath (bgArc, juce::PathStrokeType (5, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (col); g.strokePath (arc, juce::PathStrokeType (5, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (ui::ink); g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
        g.drawText (s.getName(), lab, juce::Justification::centred);
    }
};

// =================================================================================================
// Audio engine: everything that runs on the audio thread. UI talks to it through a lock-free event FIFO + atomics.
struct Ev { enum Kind : uint8_t { KeyDown, KeyUp, PadDown, PadUp, Panic, Preset } kind; int a = 0; float v = 0; };

class Engine
{
public:
    enum Source { SrcSynth, SrcSamples, SrcDrums };
    std::atomic<int> source { SrcSynth }, instrument { 0 }, octave { 0 };
    std::atomic<int> root { 0 }, scale { 0 }, chord { 0 }, arpMode { 0 }, arpRate { 2 }; std::atomic<bool> latch { false };
    std::atomic<float> bpm { 120 }, reverbSend { 0.25f }, echoSend { 0.0f }, xfade { 0.5f }, master { 0.9f };
    std::atomic<bool> localSound { true }, sendMidi { true };
    std::atomic<float> load { 0 };
    dj::Deck deckA, deckB;
    MidiLink midi;
    juce::SharedResourcePointer<SampleBank> bank;

    void push (Ev e) noexcept { const auto w = fifo.write (1); if (w.blockSize1 > 0) evs[(size_t) w.startIndex1] = e; }

    void prepare (double rate, int block)
    {
        sr = rate; maxBlock = juce::jmax (block, 4096);
        synth.prepare (rate); drums.prepare (rate);
        sampler.prepare (rate, maxBlock);
        reverb.prepare (rate, maxBlock); echo.prepare (rate, maxBlock); limiter.prepare (rate, maxBlock);
        reverb.mix.set (1); echo.mix.set (1); echo.feedback.set (0.4f); echo.division.set (5);
        deckA.prepare (rate, maxBlock); deckB.prepare (rate, maxBlock);
        sBuf.setSize (2, maxBlock); revL.assign ((size_t) maxBlock, 0); revR.assign ((size_t) maxBlock, 0);
        ecL.assign ((size_t) maxBlock, 0); ecR.assign ((size_t) maxBlock, 0); dA.setSize (2, maxBlock); dB.setSize (2, maxBlock);
    }

    void render (float* L, float* R, int n) noexcept
    {
        const auto t0 = juce::Time::getHighResolutionTicks();
        perform.root = root; perform.scale = scale; perform.chord = chord; perform.arpMode = arpMode; perform.arpRate = arpRate; perform.latch = latch;
        smidi.clear();
        auto emit = [this] (int note, float vel) noexcept { playNote (note, vel); };
        const auto r = fifo.read (fifo.getNumReady());
        auto handle = [&] (const Ev& e)
        {
            switch (e.kind)
            {
                case Ev::KeyDown: perform.keyDown (e.a + 12 * octave.load(), e.v, emit); break;
                case Ev::KeyUp:   perform.keyUp (e.a + 12 * octave.load(), emit); break;
                case Ev::PadDown: if (localSound) drums.trigger (e.a, e.v); if (sendMidi) midi.noteOn (9, 36 + e.a, e.v); break;
                case Ev::PadUp:   if (sendMidi) midi.noteOff (9, 36 + e.a); break;
                case Ev::Panic:   perform.clearArp (emit); synth.panic(); sampler.allNotesOff (true); midi.panic(); break;
                case Ev::Preset:  synth.allOff(); synth.setPatch (engine::synthPresets()[(size_t) juce::jlimit (0, 11, e.a)]); break;
            }
        };
        for (int i = 0; i < r.blockSize1; ++i) handle (evs[(size_t) (r.startIndex1 + i)]);
        for (int i = 0; i < r.blockSize2; ++i) handle (evs[(size_t) (r.startIndex2 + i)]);
        perform.tick (n, sr, bpm.load(), emit);

        std::fill (L, L + n, 0.0f); std::fill (R, R + n, 0.0f);
        synth.render (L, R, n);
        drums.render (L, R, n);
        if (auto* inst = bank->get (instrument.load())) sampler.setInstrument (inst);
        juce::AudioBuffer<float> sb (sBuf.getArrayOfWritePointers(), 2, n);
        sampler.render (sb, smidi);
        for (int i = 0; i < n; ++i) { L[i] += sb.getSample (0, i); R[i] += sb.getSample (1, i); }

        // instrument sends: reverb + tempo echo (wet only, then added)
        const float rs = reverbSend.load(), es = echoSend.load();
        for (int i = 0; i < n; ++i) { revL[(size_t) i] = L[i] * rs; revR[(size_t) i] = R[i] * rs; ecL[(size_t) i] = L[i] * es; ecR[(size_t) i] = R[i] * es; }
        fx::Context c; c.bpm = bpm.load();
        reverb.process (revL.data(), revR.data(), n, c); echo.process (ecL.data(), ecR.data(), n, c);
        for (int i = 0; i < n; ++i) { L[i] += revL[(size_t) i] - L[i] * rs + ecL[(size_t) i] - L[i] * es; R[i] += revR[(size_t) i] - R[i] * rs + ecR[(size_t) i] - R[i] * es; }

        // DJ decks with an equal-power crossfader
        deckA.render (dA.getWritePointer (0), dA.getWritePointer (1), n);
        deckB.render (dB.getWritePointer (0), dB.getWritePointer (1), n);
        const float x = xfade.load(), ga = std::cos (x * fx::kPi * 0.5f), gb = std::sin (x * fx::kPi * 0.5f);
        for (int i = 0; i < n; ++i) { L[i] += ga * dA.getSample (0, i) + gb * dB.getSample (0, i); R[i] += ga * dA.getSample (1, i) + gb * dB.getSample (1, i); }

        const float m = master.load();
        for (int i = 0; i < n; ++i) { L[i] *= m; R[i] *= m; }
        limiter.process (L, R, n, c);
        load = (float) (juce::Time::highResolutionTicksToSeconds (juce::Time::getHighResolutionTicks() - t0) / (n / sr));
    }

private:
    void playNote (int note, float vel) noexcept
    {
        note = juce::jlimit (0, 127, note);
        if (localSound)
        {
            if (source == SrcSynth) { if (vel > 0) synth.noteOn (note, vel); else synth.noteOff (note); }
            else if (source == SrcSamples) smidi.addEvent (vel > 0 ? juce::MidiMessage::noteOn (1, note, vel) : juce::MidiMessage::noteOff (1, note), 0);
            else if (vel > 0) drums.trigger (note % 8, vel);
        }
        if (sendMidi) { if (vel > 0) midi.noteOn (0, note, vel); else midi.noteOff (0, note); }
    }

    double sr = 48000; int maxBlock = 4096;
    engine::Synth synth; engine::Drums drums; engine::Perform perform;
    SamplerEngine sampler; juce::MidiBuffer smidi;
    fx::Reverb reverb; fx::Echo echo; fx::Limiter limiter;
    juce::AudioBuffer<float> sBuf, dA, dB; std::vector<float> revL, revR, ecL, ecR;
    juce::AbstractFifo fifo { 512 }; std::array<Ev, 512> evs {};
};

// =================================================================================================
// Widgets
class Keys : public juce::Component
{
public:
    std::function<void (int, float)> onNote;   // vel 0 = off
    int base = 48; std::function<bool (int)> inScale;
    void paint (juce::Graphics& g) override
    {
        const int nW = 14; const float w = (float) getWidth() / nW, h = (float) getHeight();
        for (int i = 0; i < nW; ++i)
        {
            const int n = white (i); auto r = juce::Rectangle<float> (i * w, 0, w, h).reduced (1.5f);
            g.setColour (down (n) ? ui::accent : (inScale && ! inScale (n) ? ui::ink.darker (0.45f) : ui::ink)); g.fillRoundedRectangle (r, 7);
            if (n % 12 == 0) { g.setColour (ui::dim); g.setFont (juce::FontOptions (ui::kText)); g.drawText ("C" + juce::String (n / 12 - 1), r.removeFromBottom (26), juce::Justification::centred); }
        }
        for (int i = 0; i < nW; ++i)
        {
            if (! black (i)) continue; const int n = white (i) + 1;
            auto r = juce::Rectangle<float> ((i + 0.66f) * w, 0, w * 0.68f, h * 0.58f);
            g.setColour (down (n) ? ui::accent : (inScale && ! inScale (n) ? juce::Colour (0xff3a3a3a) : juce::Colour (0xff151515))); g.fillRoundedRectangle (r, 6);
        }
    }
    void mouseDown (const juce::MouseEvent& e) override { press (e); }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        auto it = fingers.find (e.source.getIndex()); const int n = at (e.position);
        if (it != fingers.end() && it->second != n) { if (onNote) onNote (it->second, 0); fingers.erase (it); press (e); }
    }
    void mouseUp (const juce::MouseEvent& e) override
    {
        auto it = fingers.find (e.source.getIndex());
        if (it != fingers.end()) { if (onNote) onNote (it->second, 0); fingers.erase (it); repaint(); }
    }
    void releaseAll() { for (auto& f : fingers) if (onNote) onNote (f.second, 0); fingers.clear(); repaint(); }

private:
    int white (int i) const { static const int s[7] = { 0, 2, 4, 5, 7, 9, 11 }; return base + 12 * (i / 7) + s[i % 7]; }
    static bool black (int i) { const int k = i % 7; return k != 2 && k != 6; }
    bool down (int n) const { for (auto& f : fingers) if (f.second == n) return true; return false; }
    int at (juce::Point<float> p) const
    {
        const float w = getWidth() / 14.0f;
        if (p.y < getHeight() * 0.58f) for (int i = 0; i < 14; ++i) if (black (i) && p.x >= (i + 0.66f) * w && p.x < (i + 1.34f) * w) return white (i) + 1;
        return white (juce::jlimit (0, 13, (int) (p.x / w)));
    }
    void press (const juce::MouseEvent& e)
    {
        const int n = at (e.position);
        const float vel = juce::jlimit (0.35f, 1.0f, 0.35f + 0.65f * e.position.y / (float) getHeight());   // lower on the key = louder
        fingers[e.source.getIndex()] = n; if (onNote) onNote (n, vel); repaint();
    }
    std::map<int, int> fingers;
};

/** Big pad with press / release callbacks and long-press. */
class Pad : public juce::Component, private juce::Timer
{
public:
    Pad (juce::String t, juce::Colour c) : text (std::move (t)), col (c) {}
    std::function<void()> onPress, onRelease, onLong;
    juce::String text, sub; juce::Colour col; bool lit = false;
    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (3);
        g.setColour (pressed ? col.brighter (0.2f) : lit ? col.withAlpha (0.85f) : ui::panel); g.fillRoundedRectangle (r, 10);
        g.setColour (lit || pressed ? col : ui::line); g.drawRoundedRectangle (r, 10, 1.5f);
        g.setColour (lit || pressed ? juce::Colours::black : ui::ink);
        g.setFont (juce::FontOptions (juce::jlimit (ui::kText, 22.0f, r.getHeight() * 0.25f), juce::Font::bold));
        g.drawText (text, r.reduced (4), sub.isEmpty() ? juce::Justification::centred : juce::Justification::centredTop);
        if (sub.isNotEmpty()) { g.setFont (juce::FontOptions (14.0f)); g.drawText (sub, r.reduced (6), juce::Justification::centredBottom); }
    }
    void mouseDown (const juce::MouseEvent&) override { pressed = true; longFired = false; startTimer (550); repaint(); if (onPress) onPress(); }
    void mouseUp (const juce::MouseEvent&) override { pressed = false; stopTimer(); repaint(); if (onRelease && ! longFired) onRelease(); }

private:
    void timerCallback() override { stopTimer(); longFired = true; if (onLong) onLong(); }
    bool pressed = false, longFired = false;
};

/** XY pad. Optional spring back to a rest point on release. */
class XY : public juce::Component
{
public:
    std::function<void (float, float)> onMove; std::function<void()> onUp;
    juce::String xLabel, yLabel; juce::Colour col = ui::teal; float x = 0.5f, y = 0.5f; bool active = false;
    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (3);
        g.setColour (ui::panel); g.fillRoundedRectangle (r, 12); g.setColour (ui::line); g.drawRoundedRectangle (r, 12, 1.2f);
        g.setColour (ui::dim); g.setFont (juce::FontOptions (14.0f));
        g.drawText (xLabel + " >", r.reduced (10), juce::Justification::bottomRight); g.drawText ("^ " + yLabel, r.reduced (10), juce::Justification::topLeft);
        const juce::Point<float> p (r.getX() + x * r.getWidth(), r.getBottom() - y * r.getHeight());
        g.setColour (active ? col : col.withAlpha (0.35f)); g.fillEllipse (juce::Rectangle<float> (active ? 46.0f : 26.0f, active ? 46.0f : 26.0f).withCentre (p));
    }
    void mouseDown (const juce::MouseEvent& e) override { active = true; mouseDrag (e); }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        auto r = getLocalBounds().toFloat().reduced (3);
        x = juce::jlimit (0.0f, 1.0f, (e.position.x - r.getX()) / r.getWidth()); y = juce::jlimit (0.0f, 1.0f, (r.getBottom() - e.position.y) / r.getHeight());
        if (onMove) onMove (x, y); repaint();
    }
    void mouseUp (const juce::MouseEvent&) override { active = false; if (onUp) onUp(); repaint(); }
};

static void styleSlider (juce::Slider& s, juce::Slider::SliderStyle st, juce::Colour c, double lo, double hi, double v, const juce::String& name = {})
{
    s.setSliderStyle (st); s.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0); s.setRange (lo, hi, 0); s.setValue (v, juce::dontSendNotification);
    s.setColour (juce::Slider::thumbColourId, c); s.setName (name); s.setDoubleClickReturnValue (true, v);
    if (st == juce::Slider::RotaryHorizontalVerticalDrag) s.setMouseDragSensitivity (160);
}
static void cycleText (juce::TextButton& b, const juce::String& label, const juce::String& value) { b.setButtonText (label + "  " + value); }

// =================================================================================================
class PlayPage : public juce::Component
{
public:
    explicit PlayPage (Engine& e) : eng (e)
    {
        const char* srcN[] = { "SYNTH", "SAMPLES", "DRUMS" };
        for (int i = 0; i < 3; ++i)
        {
            auto* b = src.add (new juce::TextButton (srcN[i])); b->setRadioGroupId (11); b->setClickingTogglesState (true);
            b->onClick = [this, i] { if (src[i]->getToggleState()) { keys.releaseAll(); eng.source = i; refresh(); } };
            addAndMakeVisible (b);
        }
        src[0]->setToggleState (true, juce::dontSendNotification);
        for (auto* b : { &prev, &next, &octDn, &octUp, &keyB, &scaleB, &chordB, &arpB, &rateB, &latchB }) addAndMakeVisible (b);
        addAndMakeVisible (name);
        name.setJustificationType (juce::Justification::centred); name.setFont (juce::FontOptions (18.0f, juce::Font::bold));
        prev.setButtonText ("<"); next.setButtonText (">"); octDn.setButtonText ("OCT -"); octUp.setButtonText ("OCT +");
        prev.onClick = [this] { step (-1); }; next.onClick = [this] { step (1); };
        octDn.onClick = [this] { keys.releaseAll(); eng.octave = juce::jmax (-3, eng.octave - 1); refresh(); };
        octUp.onClick = [this] { keys.releaseAll(); eng.octave = juce::jmin (3, eng.octave + 1); refresh(); };
        keyB.onClick = [this] { keys.releaseAll(); eng.root = (eng.root + 1) % 12; refresh(); };
        scaleB.onClick = [this] { keys.releaseAll(); eng.scale = (eng.scale + 1) % 9; refresh(); };
        chordB.onClick = [this] { keys.releaseAll(); eng.chord = (eng.chord + 1) % 4; refresh(); };
        arpB.onClick = [this] { keys.releaseAll(); eng.arpMode = (eng.arpMode + 1) % 6; refresh(); };
        rateB.onClick = [this] { eng.arpRate = (eng.arpRate + 1) % 6; refresh(); };
        latchB.setClickingTogglesState (true); latchB.setButtonText ("LATCH");
        latchB.onClick = [this] { eng.latch = latchB.getToggleState(); if (! eng.latch) eng.push ({ Ev::Panic }); };
        styleSlider (rev, juce::Slider::LinearHorizontal, ui::teal, 0, 1, eng.reverbSend.load(), "REVERB");
        styleSlider (ech, juce::Slider::LinearHorizontal, juce::Colour (0xff4fa3ff), 0, 1, eng.echoSend.load(), "ECHO");
        rev.onValueChange = [this] { eng.reverbSend = (float) rev.getValue(); }; ech.onValueChange = [this] { eng.echoSend = (float) ech.getValue(); };
        addAndMakeVisible (rev); addAndMakeVisible (ech);
        keys.onNote = [this] (int n, float v) { eng.push ({ v > 0 ? Ev::KeyDown : Ev::KeyUp, n, v }); };
        keys.inScale = [this] (int n) { if (eng.scale.load() == 0) return true; engine::Perform p; p.root = eng.root; p.scale = eng.scale; return p.snap (n) == n; };
        addAndMakeVisible (keys);
        for (int i = 0; i < 8; ++i)
        {
            static const juce::Colour pc[] = { ui::accent, juce::Colour (0xffffd23f), ui::teal, ui::teal.darker (0.3f), juce::Colour (0xffb48cff), ui::accent.darker (0.3f), juce::Colour (0xff7be38a), juce::Colour (0xff4fa3ff) };
            auto* p = pads.add (new Pad (engine::Drums::padName (i), pc[i]));
            p->onPress = [this, i] { eng.push ({ Ev::PadDown, i, 0.9f }); }; p->onRelease = [this, i] { eng.push ({ Ev::PadUp, i, 0 }); };
            addChildComponent (p);
        }
        refresh();
    }
    void refresh()
    {
        const int s = eng.source;
        if (s == Engine::SrcSynth) name.setText (engine::synthPresets()[(size_t) preset].name, juce::dontSendNotification);
        else if (s == Engine::SrcSamples) name.setText (eng.bank->isValid() ? eng.bank->info (eng.instrument).name : juce::String ("no samples"), juce::dontSendNotification);
        else name.setText ("Drum Kit 808/909", juce::dontSendNotification);
        static const char* ch[] = { "OFF", "TRIAD", "7TH", "POWER" }; static const char* ar[] = { "OFF", "UP", "DOWN", "UP-DN", "RAND", "PLAYED" };
        static const char* rt[] = { "1/4", "1/8", "1/16", "1/32", "1/8T", "1/16T" };
        cycleText (keyB, "KEY", engine::noteName (eng.root)); cycleText (scaleB, "SCALE", engine::scales()[(size_t) eng.scale.load()].name);
        cycleText (chordB, "CHORD", ch[eng.chord.load()]); cycleText (arpB, "ARP", ar[eng.arpMode.load()]); cycleText (rateB, "RATE", rt[eng.arpRate.load()]);
        octDn.setButtonText ("OCT -  (" + juce::String (eng.octave.load()) + ")");
        keys.setVisible (s != Engine::SrcDrums); for (auto* p : pads) p->setVisible (s == Engine::SrcDrums);
        keys.repaint();
    }
    void resized() override
    {
        auto r = getLocalBounds().reduced (ui::kGap);
        auto row1 = r.removeFromTop (ui::kTouch); r.removeFromTop (ui::kGap);
        auto row2 = r.removeFromTop (ui::kTouch); r.removeFromTop (ui::kGap);
        const int w = row1.getWidth();
        for (auto* b : src) b->setBounds (row1.removeFromLeft (w * 9 / 100));
        row1.removeFromLeft (ui::kGap);
        octUp.setBounds (row1.removeFromRight (w * 9 / 100)); octDn.setBounds (row1.removeFromRight (w * 12 / 100)); row1.removeFromRight (ui::kGap);
        prev.setBounds (row1.removeFromLeft (ui::kTouch + 16)); next.setBounds (row1.removeFromRight (ui::kTouch + 16)); name.setBounds (row1);
        const int bw = row2.getWidth() / 8;
        for (auto* b : { &keyB, &scaleB, &chordB, &arpB, &rateB, &latchB }) b->setBounds (row2.removeFromLeft (bw));
        rev.setBounds (row2.removeFromLeft (bw).reduced (2)); ech.setBounds (row2.reduced (2));
        keys.setBounds (r);
        const int pw = r.getWidth() / 4, ph = r.getHeight() / 2;
        for (int i = 0; i < 8; ++i) pads[i]->setBounds (r.getX() + (i % 4) * pw, r.getY() + (i / 4) * ph, pw, ph);
    }

private:
    void step (int d)
    {
        keys.releaseAll();
        if (eng.source == Engine::SrcSynth) { preset = (preset + d + 12) % 12; eng.push ({ Ev::Preset, preset }); }
        else if (eng.source == Engine::SrcSamples && eng.bank->isValid())
        {
            const int i = (eng.instrument + d + eng.bank->size()) % eng.bank->size();
            eng.bank->request (i); eng.instrument = i;
        }
        refresh();
    }
    Engine& eng; int preset = 0;
    juce::OwnedArray<juce::TextButton> src; juce::TextButton prev, next, octDn, octUp, keyB, scaleB, chordB, arpB, rateB, latchB;
    juce::Label name; juce::Slider rev, ech; Keys keys; juce::OwnedArray<Pad> pads;
};

// =================================================================================================
class ControlPage : public juce::Component
{
public:
    explicit ControlPage (Engine& e) : eng (e)
    {
        for (int i = 0; i < 8; ++i)
        {
            auto* s = faders.add (new juce::Slider());
            styleSlider (*s, juce::Slider::LinearVertical, i < 4 ? ui::accent : ui::teal, 0, 127, 100, juce::String (i + 1));
            s->onValueChange = [this, i] { eng.midi.cc (0, 20 + i, (int) faders[i]->getValue()); };
            addAndMakeVisible (s);
        }
        xy.xLabel = "CC12"; xy.yLabel = "CC13";
        xy.onMove = [this] (float x, float y) { eng.midi.cc (0, 12, (int) (x * 127)); eng.midi.cc (0, 13, (int) (y * 127)); };
        addAndMakeVisible (xy);
        static const char* tn[] = { "<<", "PLAY", "STOP", "REC", "PAT/SONG", ">>", "METRO", "UNDO", "CH <", "CH >", "PAT <", "PAT >" };
        for (int i = 0; i < 12; ++i)
        {
            auto* p = transport.add (new Pad (tn[i], i == 3 ? ui::warn : ui::accent));
            p->onPress = [this, i] { eng.midi.cc (0, 102 + i, 127); }; p->onRelease = [this, i] { eng.midi.cc (0, 102 + i, 0); };
            addAndMakeVisible (p);
        }
    }
    void paint (juce::Graphics& g) override
    {
        if (! eng.midi.connected())
        {
            g.setColour (ui::dim); g.setFont (juce::FontOptions (ui::kText));
            g.drawText ("Not connected to a PC. Open SETUP to pick USB/Bluetooth MIDI or the Wi-Fi bridge.", getLocalBounds().removeFromTop (22), juce::Justification::centred);
        }
    }
    void resized() override
    {
        auto r = getLocalBounds().reduced (ui::kGap); r.removeFromTop (20);
        auto tr = r.removeFromBottom (ui::kTouch + 8); r.removeFromBottom (ui::kGap);
        const int tw = tr.getWidth() / 12; for (auto* p : transport) p->setBounds (tr.removeFromLeft (tw));
        auto fa = r.removeFromLeft (r.getWidth() * 60 / 100); const int fw = fa.getWidth() / 8;
        for (auto* s : faders) s->setBounds (fa.removeFromLeft (fw).reduced (3, 0));
        r.removeFromLeft (ui::kGap); xy.setBounds (r);
    }

private:
    Engine& eng; juce::OwnedArray<juce::Slider> faders; XY xy; juce::OwnedArray<Pad> transport;
};

// =================================================================================================
class Waves : public juce::Component
{
public:
    Waves (Engine& e) : eng (e) {}
    std::function<void (bool, double)> onScrub;
    void paint (juce::Graphics& g) override
    {
        g.fillAll (ui::bg);
        lane (g, eng.deckA, getLocalBounds().removeFromTop (getHeight() / 2).reduced (0, 2), ui::accent, "A");
        lane (g, eng.deckB, getLocalBounds().removeFromBottom (getHeight() / 2).reduced (0, 2), ui::deckB, "B");
    }
    void mouseDown (const juce::MouseEvent& e) override { dragA = e.position.y < getHeight() / 2; lastX = e.position.x; }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        auto& d = dragA ? eng.deckA : eng.deckB; const double secPerPx = 8.0 / juce::jmax (1, getWidth() - 120);
        const float dx = e.position.x - lastX; lastX = e.position.x;
        if (d.playing) { d.nudge = juce::jlimit (-0.3f, 0.3f, -dx * 0.02f); } else d.seek (d.pos - dx * secPerPx);
    }
    void mouseUp (const juce::MouseEvent&) override { eng.deckA.nudge = 0; eng.deckB.nudge = 0; }

private:
    void lane (juce::Graphics& g, dj::Deck& d, juce::Rectangle<int> r, juce::Colour c, const char* k)
    {
        auto info = r.removeFromLeft (120); auto* t = d.track.load();
        g.setColour (ui::panel); g.fillRect (info); g.fillRect (r);
        g.setColour (c); g.setFont (juce::FontOptions (20.0f, juce::Font::bold)); g.drawText (k, info.removeFromLeft (26), juce::Justification::centred);
        g.setFont (juce::FontOptions (16.0f, juce::Font::bold)); g.setColour (ui::ink);
        const float bpm = d.effectiveBpm();
        g.drawText (bpm > 0 ? juce::String (bpm, 1) + " BPM" : juce::String ("--- BPM"), info.removeFromTop (info.getHeight() / 2), juce::Justification::centredLeft);
        g.setFont (juce::FontOptions (14.0f)); g.setColour (ui::dim);
        auto tm = [] (double s) { return juce::String ((int) s / 60) + ":" + juce::String ((int) s % 60).paddedLeft ('0', 2); };
        g.drawText (t ? tm (d.pos) + " / " + tm (t->seconds()) : juce::String ("empty"), info, juce::Justification::centredLeft);
        if (! t || t->peaks.empty()) { g.setColour (ui::dim); g.drawText ("LOAD a track", r, juce::Justification::centred); return; }
        const float mid = (float) r.getCentreY(), hh = r.getHeight() * 0.46f; const double win = 8.0, now = d.pos;
        g.setColour (c.withAlpha (0.8f));
        for (int x = 0; x < r.getWidth(); x += 2)
        {
            const double s = now + ((double) x / r.getWidth() - 0.5) * win; const int f = (int) (s * 100);
            if (f < 0 || f >= (int) t->peaks.size()) continue;
            const float v = juce::jmin (1.0f, t->peaks[(size_t) f] * 1.3f) * hh; g.fillRect ((float) (r.getX() + x), mid - v, 1.5f, v * 2);
        }
        if (t->bpm > 0)
        {
            const double b = 60.0 / t->bpm; g.setColour (ui::ink.withAlpha (0.25f));
            for (double s = t->firstBeat + std::ceil ((now - win / 2 - t->firstBeat) / b) * b; s < now + win / 2; s += b)
                g.fillRect ((float) r.getX() + (float) ((s - now) / win + 0.5) * r.getWidth(), (float) r.getY(), 1.0f, (float) r.getHeight());
        }
        if (d.loopB.load() > d.loopA.load() && d.loopA.load() >= 0)
        {
            const float x0 = (float) r.getX() + (float) ((d.loopA - now) / win + 0.5) * r.getWidth(), x1 = (float) r.getX() + (float) ((d.loopB - now) / win + 0.5) * r.getWidth();
            g.setColour (ui::teal.withAlpha (0.18f)); g.fillRect (juce::Rectangle<float> (x0, (float) r.getY(), x1 - x0, (float) r.getHeight()).getIntersection (r.toFloat()));
        }
        g.setColour (ui::warn); g.fillRect ((float) r.getCentreX() - 1, (float) r.getY(), 2.0f, (float) r.getHeight());
    }
    Engine& eng; bool dragA = true; float lastX = 0;
};

class DeckPanel : public juce::Component
{
public:
    DeckPanel (Engine& e, dj::Deck& d, dj::Deck& other, juce::Colour c, bool left) : eng (e), deck (d), oth (other), col (c), isLeft (left)
    {
        auto mk = [this] (const char* t) { auto* p = btns.add (new Pad (t, col)); addAndMakeVisible (p); return p; };
        load = mk ("LOAD"); play = mk ("PLAY"); cue = mk ("CUE"); sync = mk ("SYNC");
        load->onRelease = [this] { if (onLoad) onLoad(); };
        play->onPress = [this] { deck.playing = ! deck.playing.load(); };
        cue->onPress = [this] { if (deck.playing) { deck.playing = false; deck.seek (deck.cuePoint); } else { deck.cuePoint = deck.quantize (deck.pos); deck.seek (deck.cuePoint); deck.playing = true; cueHeld = true; } };
        cue->onRelease = [this] { if (cueHeld) { deck.playing = false; deck.seek (deck.cuePoint); cueHeld = false; } };
        sync->onPress = [this] { deck.syncTo (oth); };
        for (int i = 0; i < 4; ++i)
        {
            auto* p = hot.add (new Pad ("HOT " + juce::String (i + 1), col)); addAndMakeVisible (p);
            p->onPress = [this, i] { auto& h = deck.hot[(size_t) i]; if (h.load() > 0) { deck.seek (h); deck.playing = true; } else h = deck.quantize (deck.pos) + 1e-6; };
            p->onLong = [this, i] { deck.hot[(size_t) i] = 0; };
        }
        static const double lb[] = { 1, 2, 4, 8 };
        for (int i = 0; i < 4; ++i)
        {
            auto* p = loops.add (new Pad ("LOOP " + juce::String ((int) lb[i]), ui::teal)); addAndMakeVisible (p);
            p->onPress = [this, i] { const bool on = loopSel == i; deck.setLoopBeats (on ? 0 : lb[i]); loopSel = on ? -1 : i; };
        }
        // FX view
        for (int i = 0; i < dj::Deck::FxCount; ++i)
        {
            auto* p = fxSel.add (new Pad (dj::Deck::fxName (i), ui::teal)); addChildComponent (p);
            p->onPress = [this, i] { deck.fxSlot = i; };
        }
        fxPad.xLabel = "AMOUNT"; fxPad.yLabel = "TIME / CHARACTER"; fxPad.col = col;
        fxPad.onMove = [this] (float x, float y) { deck.fxAmount = x; deck.fxParam = y; };
        fxPad.onUp = [this] { if (! fxHold.getToggleState()) { deck.fxAmount = 0; fxPad.x = 0; fxPad.repaint(); } };
        fxHold.setButtonText ("HOLD FX"); fxHold.setClickingTogglesState (true);
        fxHold.onClick = [this] { if (! fxHold.getToggleState()) deck.fxAmount = 0; };
        addChildComponent (fxPad); addChildComponent (fxHold);
        const char* en[] = { "LOW", "MID", "HIGH", "FILTER" };
        for (int i = 0; i < 4; ++i)
        {
            auto* s = eq.add (new juce::Slider()); styleSlider (*s, juce::Slider::RotaryHorizontalVerticalDrag, i == 3 ? ui::teal : col, -1, 1, 0, en[i]);
            s->onValueChange = [this, i, s] { const float v = (float) s->getValue(); if (i == 0) deck.eqLo = v; else if (i == 1) deck.eqMid = v; else if (i == 2) deck.eqHi = v; else deck.setFilter (v); };
            addChildComponent (s);
        }
        styleSlider (pitch, juce::Slider::LinearVertical, col, -0.16, 0.16, 0, "PITCH"); pitch.onValueChange = [this] { deck.pitch = (float) -pitch.getValue(); };
        styleSlider (vol, juce::Slider::LinearVertical, col, 0, 1.1, 0.9, "VOL"); vol.onValueChange = [this] { deck.volume = (float) vol.getValue(); };
        addAndMakeVisible (pitch); addAndMakeVisible (vol);
    }
    std::function<void()> onLoad;
    void setFxView (bool fxView)
    {
        fxMode = fxView;
        for (auto* p : btns) p->setVisible (! fxView); for (auto* p : hot) p->setVisible (! fxView); for (auto* p : loops) p->setVisible (! fxView);
        for (auto* p : fxSel) p->setVisible (fxView); for (auto* s : eq) s->setVisible (fxView); fxPad.setVisible (fxView); fxHold.setVisible (fxView);
        resized();
    }
    void tick()
    {
        play->lit = deck.playing; play->text = deck.playing ? "PAUSE" : "PLAY";
        for (int i = 0; i < 4; ++i) hot[i]->lit = deck.hot[(size_t) i].load() > 0;
        for (int i = 0; i < 4; ++i) loops[i]->lit = loopSel == i && deck.loopB.load() > 0;
        for (int i = 0; i < dj::Deck::FxCount; ++i) fxSel[i]->lit = deck.fxSlot.load() == i;
        sync->lit = deck.track.load() && oth.track.load() && std::abs (deck.effectiveBpm() - oth.effectiveBpm()) < 0.05f && deck.effectiveBpm() > 0;
        for (auto* p : btns) p->repaint(); for (auto* p : hot) p->repaint(); for (auto* p : loops) p->repaint(); for (auto* p : fxSel) p->repaint();
    }
    void resized() override
    {
        auto r = getLocalBounds();
        auto side = isLeft ? r.removeFromLeft (ui::kTouch * 2 + 8) : r.removeFromRight (ui::kTouch * 2 + 8);
        pitch.setBounds (side.removeFromLeft (side.getWidth() / 2).reduced (2)); vol.setBounds (side.reduced (2));
        r.reduce (4, 0);
        if (! fxMode)
        {
            const int rh = r.getHeight() / 3, bw = r.getWidth() / 4;
            auto r1 = r.removeFromTop (rh), r2 = r.removeFromTop (rh), r3 = r;
            for (auto* p : btns) p->setBounds (r1.removeFromLeft (bw));
            for (auto* p : hot) p->setBounds (r2.removeFromLeft (bw));
            for (auto* p : loops) p->setBounds (r3.removeFromLeft (bw));
        }
        else
        {
            auto sel = r.removeFromTop (juce::jmax (ui::kTouch * 2, r.getHeight() * 36 / 100)); const int bw = sel.getWidth() / 4, bh = sel.getHeight() / 2;
            for (int i = 0; i < dj::Deck::FxCount; ++i) fxSel[i]->setBounds (sel.getX() + (i % 4) * bw, sel.getY() + (i / 4) * bh, bw, bh);
            auto knobs = r.removeFromLeft (r.getWidth() * 42 / 100); const int kh = knobs.getHeight() / 2, kw = knobs.getWidth() / 2;
            for (int i = 0; i < 4; ++i) eq[i]->setBounds (knobs.getX() + (i % 2) * kw, knobs.getY() + (i / 2) * kh, kw, kh);
            fxHold.setBounds (r.removeFromBottom (ui::kTouch)); fxPad.setBounds (r);
        }
    }

private:
    Engine& eng; dj::Deck& deck; dj::Deck& oth; juce::Colour col; bool isLeft, fxMode = false, cueHeld = false; int loopSel = -1;
    juce::OwnedArray<Pad> btns, hot, loops, fxSel; Pad* load {}; Pad* play {}; Pad* cue {}; Pad* sync {};
    XY fxPad; juce::TextButton fxHold; juce::OwnedArray<juce::Slider> eq; juce::Slider pitch, vol;
};

class DjPage : public juce::Component, private juce::Timer
{
public:
    explicit DjPage (Engine& e) : eng (e), waves (e), a (e, e.deckA, e.deckB, ui::accent, true), b (e, e.deckB, e.deckA, ui::deckB, false)
    {
        addAndMakeVisible (waves); addAndMakeVisible (a); addAndMakeVisible (b);
        styleSlider (xf, juce::Slider::LinearHorizontal, ui::ink, 0, 1, 0.5, ""); xf.onValueChange = [this] { eng.xfade = (float) xf.getValue(); };
        addAndMakeVisible (xf);
        view.setButtonText ("FX"); view.setClickingTogglesState (true);
        view.onClick = [this] { a.setFxView (view.getToggleState()); b.setFxView (view.getToggleState()); view.setButtonText (view.getToggleState() ? "DECKS" : "FX"); };
        addAndMakeVisible (view);
        a.onLoad = [this] { loadInto (eng.deckA); }; b.onLoad = [this] { loadInto (eng.deckB); };
        formats.registerBasicFormats();
        startTimerHz (30);
    }
    void paint (juce::Graphics& g) override
    {
        if (busy.isNotEmpty()) { g.setColour (ui::teal); g.setFont (juce::FontOptions (ui::kText)); g.drawText (busy, centre.withHeight (24), juce::Justification::centred); }
    }
    void resized() override
    {
        auto r = getLocalBounds().reduced (ui::kGap);
        waves.setBounds (r.removeFromTop (juce::jmax (84, r.getHeight() * 26 / 100))); r.removeFromTop (ui::kGap);
        centre = r.withSizeKeepingCentre (juce::jmax (130, r.getWidth() * 15 / 100), r.getHeight()).withX (r.getCentreX() - juce::jmax (130, r.getWidth() * 15 / 100) / 2);
        const int cw = centre.getWidth();
        a.setBounds (r.removeFromLeft ((r.getWidth() - cw) / 2)); b.setBounds (r.removeFromRight (r.getWidth() - cw));
        auto c = r.reduced (4, 0); c.removeFromTop (28);
        view.setBounds (c.removeFromTop (ui::kTouch + 8)); c.removeFromTop (ui::kGap);
        xf.setBounds (c.removeFromBottom (ui::kTouch + 4));
    }

private:
    void timerCallback() override
    {
        waves.repaint(); a.tick(); b.tick();
        const auto now = juce::Time::getMillisecondCounter();   // free replaced tracks after the audio thread has moved on
        for (auto it = retired.begin(); it != retired.end();) if (now - it->second > 3000) it = retired.erase (it); else ++it;
    }
    void loadInto (dj::Deck& d)
    {
        chooser = std::make_unique<juce::FileChooser> ("Load track", juce::File(), "*.mp3;*.wav;*.flac;*.ogg;*.aif;*.aiff");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [this, &d] (const juce::FileChooser& fc)
        {
            const auto url = fc.getURLResult(); if (url.isEmpty()) return;
            busy = "decoding..."; repaint();
            juce::Component::SafePointer<DjPage> safe (this);
            juce::Thread::launch ([safe, url, &d, this]
            {
                auto t = std::make_unique<dj::Track>();
                std::unique_ptr<juce::InputStream> in (url.isLocalFile() ? url.getLocalFile().createInputStream().release()
                                                                         : url.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)).release());
                juce::String err;
                if (in)
                {
                    juce::MemoryBlock mb; in->readIntoMemoryBlock (mb);
                    std::unique_ptr<juce::AudioFormatReader> rd (formats.createReaderFor (std::make_unique<juce::MemoryInputStream> (mb, false)));
                    if (rd && rd->lengthInSamples > 0 && rd->lengthInSamples < (juce::int64) 48000 * 60 * 30)
                    {
                        const int n = (int) rd->lengthInSamples; juce::AudioBuffer<float> buf ((int) juce::jmin (2u, rd->numChannels), n);
                        rd->read (&buf, 0, n, 0, true, true);
                        t->L.assign (buf.getReadPointer (0), buf.getReadPointer (0) + n);
                        t->R.assign (buf.getReadPointer (buf.getNumChannels() - 1), buf.getReadPointer (buf.getNumChannels() - 1) + n);
                        t->sampleRate = rd->sampleRate; t->name = url.getFileName().toStdString();
                        dj::analyse (*t);
                    }
                    else err = "could not decode this file";
                }
                else err = "could not open the file";
                juce::MessageManager::callAsync ([safe, tr = std::shared_ptr<dj::Track> (t.release()), err, &d]() mutable
                {
                    if (! safe) return;
                    safe->busy = err; safe->repaint();
                    if (err.isNotEmpty() || tr->L.empty()) return;
                    d.playing = false;
                    auto* old = d.track.exchange (tr.get());
                    safe->owned.push_back (tr);
                    for (auto it = safe->owned.begin(); it != safe->owned.end(); ++it)
                        if (it->get() == old) { safe->retired.push_back ({ *it, juce::Time::getMillisecondCounter() }); safe->owned.erase (it); break; }
                    d.seek (tr->firstBeat); d.cuePoint = tr->firstBeat; d.loopA = -1; d.loopB = -1;
                    for (auto& h : d.hot) h = 0;
                });
            });
        });
    }
    Engine& eng; Waves waves; DeckPanel a, b; juce::Slider xf; juce::TextButton view; juce::Rectangle<int> centre;
    juce::AudioFormatManager formats; std::unique_ptr<juce::FileChooser> chooser; juce::String busy;
    std::vector<std::shared_ptr<dj::Track>> owned; std::vector<std::pair<std::shared_ptr<dj::Track>, juce::uint32>> retired;
};

// =================================================================================================
class SetupPage : public juce::Component, private juce::Timer
{
public:
    explicit SetupPage (Engine& e) : eng (e)
    {
        title (wifiT, "WI-FI BRIDGE  (run START-WINDOWS.bat on the PC, then type its IP)"); title (usbT, "USB / BLUETOOTH MIDI OUT"); title (sndT, "SOUND");
        ip.setText (juce::PropertiesFile::Options().applicationName.isEmpty() ? juce::String() : juce::String(), false);
        ip.setTextToShowWhenEmpty ("192.168.0.100", ui::dim); ip.setFont (juce::FontOptions (18.0f)); ip.setInputRestrictions (40, "0123456789.abcdefghijklmnopqrstuvwxyz-");
        ip.setJustification (juce::Justification::centredLeft);
        ip.onReturnKey = [this] { connect.triggerClick(); };
        connect.setButtonText ("CONNECT"); connect.onClick = [this] { eng.midi.connectWifi (ip.getText()); props().setValue ("ip", ip.getText()); };
        refresh.setButtonText ("REFRESH"); refresh.onClick = [this] { rebuild(); };
        local.setButtonText ("PHONE SOUND"); local.setClickingTogglesState (true); local.setToggleState (true, juce::dontSendNotification);
        local.onClick = [this] { eng.localSound = local.getToggleState(); eng.push ({ Ev::Panic }); };
        toPc.setButtonText ("SEND NOTES TO PC"); toPc.setClickingTogglesState (true); toPc.setToggleState (true, juce::dontSendNotification);
        toPc.onClick = [this] { eng.sendMidi = toPc.getToggleState(); eng.push ({ Ev::Panic }); };
        styleSlider (bpm, juce::Slider::LinearHorizontal, ui::accent, 60, 180, 120, "TEMPO 120"); bpm.onValueChange = [this] { eng.bpm = (float) std::round (bpm.getValue()); bpm.setName ("TEMPO " + juce::String ((int) eng.bpm.load())); bpm.repaint(); };
        for (auto* c : std::initializer_list<juce::Component*> { &ip, &connect, &refresh, &local, &toPc, &bpm, &status, &about }) addAndMakeVisible (c);
        status.setFont (juce::FontOptions (ui::kText)); status.setColour (juce::Label::textColourId, ui::teal);
        about.setFont (juce::FontOptions (14.0f)); about.setColour (juce::Label::textColourId, ui::dim); about.setJustificationType (juce::Justification::topLeft);
        about.setText ("PocketKeys 3.0 alpha. Native C++ (JUCE, Oboe). Licensed AGPLv3.\nSampled instruments: FluidR3 GM by Frank Wen (MIT). FL transport needs fl_script/device_PocketKeys.py on the PC.", juce::dontSendNotification);
        ip.setText (props().getValue ("ip"), false);
        rebuild(); startTimerHz (2);
    }
    void resized() override
    {
        auto r = getLocalBounds().reduced (ui::kGap * 2);
        auto left = r.removeFromLeft (r.getWidth() / 2 - ui::kGap); r.removeFromLeft (ui::kGap * 2);
        wifiArea = left.removeFromTop (24); auto row = left.removeFromTop (ui::kTouch + 4);
        connect.setBounds (row.removeFromRight (130)); ip.setBounds (row.reduced (0, 2)); left.removeFromTop (ui::kGap);
        status.setBounds (left.removeFromTop (28)); left.removeFromTop (ui::kGap);
        sndArea = left.removeFromTop (24); row = left.removeFromTop (ui::kTouch + 4);
        local.setBounds (row.removeFromLeft (row.getWidth() / 2)); toPc.setBounds (row);
        left.removeFromTop (ui::kGap); bpm.setBounds (left.removeFromTop (ui::kTouch));
        left.removeFromTop (ui::kGap); about.setBounds (left);
        usbArea = r.removeFromTop (24); refresh.setBounds (r.removeFromBottom (ui::kTouch));
        for (auto* b : devs) { b->setBounds (r.removeFromTop (ui::kTouch + 4)); r.removeFromTop (4); }
    }
    void paint (juce::Graphics& g) override
    {
        g.setColour (ui::dim); g.setFont (juce::FontOptions (14.0f, juce::Font::bold));
        g.drawText (wifiT, wifiArea, juce::Justification::centredLeft); g.drawText (usbT, usbArea, juce::Justification::centredLeft); g.drawText (sndT, sndArea, juce::Justification::centredLeft);
    }

private:
    static juce::PropertiesFile& props()
    {
        static juce::PropertiesFile p ([] { juce::PropertiesFile::Options o; o.applicationName = "PocketKeys"; o.filenameSuffix = ".settings"; o.osxLibrarySubFolder = "Application Support"; return o; }());
        return p;
    }
    static void title (juce::String& s, const char* t) { s = t; }
    void rebuild()
    {
        devs.clear();
        for (auto& d : eng.midi.devices())
        {
            auto* b = devs.add (new juce::TextButton (d.name)); b->setRadioGroupId (21); b->setClickingTogglesState (true);
            b->onClick = [this, b, id = d.identifier] { if (b->getToggleState()) eng.midi.openDevice (id); };
            addAndMakeVisible (b);
        }
        if (devs.isEmpty()) { auto* b = devs.add (new juce::TextButton ("No MIDI devices. Plug USB, set USB mode to MIDI, tap REFRESH")); b->setEnabled (false); addAndMakeVisible (b); }
        resized();
    }
    void timerCallback() override { status.setText (eng.midi.status(), juce::dontSendNotification); }
    Engine& eng; juce::String wifiT, usbT, sndT; juce::Rectangle<int> wifiArea, usbArea, sndArea;
    juce::TextEditor ip; juce::TextButton connect, refresh, local, toPc; juce::Slider bpm; juce::Label status, about; juce::OwnedArray<juce::TextButton> devs;
};

// =================================================================================================
class MainComponent : public juce::AudioAppComponent, private juce::Timer
{
public:
    MainComponent() : play (eng), control (eng), dj (eng), setup (eng)
    {
        setLookAndFeel (&look);
        const char* names[] = { "PLAY", "CONTROL", "DJ", "SETUP" };
        juce::Component* pages[] = { &play, &control, &dj, &setup };
        for (int i = 0; i < 4; ++i)
        {
            auto* b = tabs.add (new juce::TextButton (names[i])); b->setRadioGroupId (1); b->setClickingTogglesState (true);
            b->onClick = [this, i] { if (tabs[i]->getToggleState()) show (i); };
            addAndMakeVisible (b); addChildComponent (pages[i]);
        }
        panic.setButtonText ("PANIC"); panic.setColour (juce::TextButton::buttonColourId, ui::warn.darker (0.5f));
        panic.onClick = [this] { eng.push ({ Ev::Panic }); eng.deckA.fxAmount = 0; eng.deckB.fxAmount = 0; };
        addAndMakeVisible (panic);
        tabs[0]->setToggleState (true, juce::dontSendNotification); show (0);
        if (eng.bank->isValid()) eng.bank->request (0);
        setSize (900, 410);
        setAudioChannels (0, 2);
        startTimerHz (3);
    }
    ~MainComponent() override { shutdownAudio(); setLookAndFeel (nullptr); }
    void prepareToPlay (int block, double rate) override { eng.prepare (rate, block); }
    void getNextAudioBlock (const juce::AudioSourceChannelInfo& info) override
    {
        auto* L = info.buffer->getWritePointer (0, info.startSample);
        auto* R = info.buffer->getNumChannels() > 1 ? info.buffer->getWritePointer (1, info.startSample) : L;
        for (int done = 0; done < info.numSamples;)   // engine buffers are sized to the prepared block; split anything larger
        {
            const int n = juce::jmin (4096, info.numSamples - done);
            eng.render (L + done, R + done, n); done += n;
        }
    }
    void releaseResources() override {}
    void paint (juce::Graphics& g) override
    {
        g.fillAll (ui::bg);
        g.setColour (ui::dim); g.setFont (juce::FontOptions (14.0f)); g.drawText (status, statusArea, juce::Justification::centredRight);
    }
    void resized() override
    {
        auto r = getLocalBounds(); auto top = r.removeFromTop (ui::kTouch + 8).reduced (ui::kGap, 4);
        for (auto* b : tabs) b->setBounds (top.removeFromLeft (juce::jmin (130, top.getWidth() / 7)));
        panic.setBounds (top.removeFromRight (100)); statusArea = top.reduced (8, 0);
        for (auto* p : std::initializer_list<juce::Component*> { &play, &control, &dj, &setup }) p->setBounds (r);
    }

private:
    void show (int i) { play.setVisible (i == 0); control.setVisible (i == 1); dj.setVisible (i == 2); setup.setVisible (i == 3); if (i == 0) play.refresh(); }
    void timerCallback() override
    {
        juce::String s;
        if (auto* dev = deviceManager.getCurrentAudioDevice())
        {
            const double sr = dev->getCurrentSampleRate(); const int buf = dev->getCurrentBufferSizeSamples();
            s << dev->getTypeName() << "  " << juce::String (1000.0 * (buf + dev->getOutputLatencyInSamples()) / juce::jmax (1.0, sr), 1) << " ms  dsp " << juce::roundToInt (eng.load.load() * 100) << "%   ";
        }
        s << eng.midi.status();
        if (s != status) { status = s; repaint (statusArea); }
    }
    Look look; Engine eng;
    PlayPage play; ControlPage control; DjPage dj; SetupPage setup;
    juce::OwnedArray<juce::TextButton> tabs; juce::TextButton panic; juce::Rectangle<int> statusArea; juce::String status;
};
} // namespace pk

// =================================================================================================
class PocketKeysApp : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "PocketKeys"; }
    const juce::String getApplicationVersion() override { return "3.0.0"; }
    bool moreThanOneInstanceAllowed() override { return false; }
    void initialise (const juce::String&) override { window.reset (new Window()); }
    void shutdown() override { window = nullptr; }

private:
    struct Window : juce::DocumentWindow
    {
        Window() : DocumentWindow ("PocketKeys", juce::Colour (0xff0e0e0e), allButtons)
        {
            setUsingNativeTitleBar (true); setContentOwned (new pk::MainComponent(), true);
           #if JUCE_ANDROID || JUCE_IOS
            setTitleBarHeight (0); setFullScreen (true);
            juce::Desktop::getInstance().setKioskModeComponent (this, false);
           #else
            setResizable (true, true); centreWithSize (getWidth(), getHeight());
           #endif
            setVisible (true);
        }
        void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
    };
    std::unique_ptr<Window> window;
};

START_JUCE_APPLICATION (PocketKeysApp)
