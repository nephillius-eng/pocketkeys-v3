#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <mutex>

namespace pk
{
/** One recorded note of an instrument (mono, decoded). */
struct Zone
{
    int key = 60;
    double sampleRate = 44100.0;
    juce::AudioBuffer<float> audio;
};

/** A decoded, ready-to-play instrument. Never freed while the bank lives, so the audio
    thread can keep raw pointers to it without locks. */
struct Instrument
{
    juce::String id, name, category;
    int program = 0;
    std::vector<Zone> zones;   // sorted by key, ascending

    /** Nearest recorded key (ties go to the lower key, same as the phone app). */
    const Zone* nearest (int note) const noexcept;
};

struct InstrumentInfo
{
    struct Z { int key; juce::int64 off, len; };
    juce::String id, name, category;
    int program = 0;
    std::vector<Z> zones;
};

/** The phone app's sample library, embedded in the plugin binary (Resources/pocketkeys.pkbank).
    Shared by every plugin instance through juce::SharedResourcePointer.
    Instruments are decoded on a background thread; the audio thread only does lock-free reads. */
class SampleBank : private juce::Thread
{
public:
    SampleBank();
    ~SampleBank() override;

    bool isValid() const noexcept                   { return ! infos.empty(); }
    int size() const noexcept                       { return (int) infos.size(); }
    const InstrumentInfo& info (int i) const        { return infos[(size_t) i]; }
    int indexOf (const juce::String& id) const;

    /** Lock-free; nullptr while not decoded yet. Safe on the audio thread. */
    const Instrument* get (int index) const noexcept;
    /** Real-time safe: asks the loader thread to decode this instrument. */
    void request (int index) noexcept;
    /** Blocking decode (message thread / tests / state restore). */
    const Instrument* loadNow (int index);

    juce::String error;

private:
    void run() override;

    std::vector<InstrumentInfo> infos;
    const char* data = nullptr;
    size_t dataSize = 0;
    std::unique_ptr<std::atomic<const Instrument*>[]> slots;
    std::vector<std::unique_ptr<Instrument>> owned;
    std::mutex loadLock;
    std::atomic<int> wanted { -1 };
};
} // namespace pk
