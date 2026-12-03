#include "SampleBank.h"
#include "BinaryData.h"

namespace pk
{
const Zone* Instrument::nearest (int note) const noexcept
{
    const Zone* best = nullptr;
    for (auto& z : zones)
        if (best == nullptr || std::abs (z.key - note) < std::abs (best->key - note))
            best = &z;
    return best;
}

SampleBank::SampleBank() : juce::Thread ("PocketKeys sample loader")
{
    auto* raw = BinaryData::pocketkeys_pkbank;
    const auto size = (size_t) BinaryData::pocketkeys_pkbankSize;

    if (size < 8 || std::memcmp (raw, "PKB1", 4) != 0) { error = "sample bank missing or corrupt"; return; }
    juce::uint32 jsonLen = 0;
    std::memcpy (&jsonLen, raw + 4, 4);
    jsonLen = juce::ByteOrder::swapIfBigEndian (jsonLen);
    if (8 + (size_t) jsonLen > size) { error = "sample bank header corrupt"; return; }

    auto meta = juce::JSON::parse (juce::String::fromUTF8 (raw + 8, (int) jsonLen));
    data = raw + 8 + jsonLen;
    dataSize = size - 8 - jsonLen;

    if (auto* arr = meta["instruments"].getArray())
    {
        for (auto& v : *arr)
        {
            InstrumentInfo in;
            in.id = v["id"].toString();
            in.name = v["name"].toString();
            in.category = v["cat"].toString();
            in.program = (int) v["prog"];
            if (auto* zs = v["zones"].getArray())
                for (auto& z : *zs)
                {
                    InstrumentInfo::Z zz { (int) z["key"], (juce::int64) z["off"], (juce::int64) z["len"] };
                    if (zz.off >= 0 && zz.len > 0 && (size_t) (zz.off + zz.len) <= dataSize)   // skip damaged entries
                        in.zones.push_back (zz);
                }
            if (! in.zones.empty())
                infos.push_back (std::move (in));
        }
    }

    if (infos.empty()) { error = "sample bank has no instruments"; return; }

    slots.reset (new std::atomic<const Instrument*>[infos.size()]);
    for (size_t i = 0; i < infos.size(); ++i)
        slots[i].store (nullptr);

    startThread (juce::Thread::Priority::low);
}

SampleBank::~SampleBank()
{
    stopThread (4000);
}

int SampleBank::indexOf (const juce::String& id) const
{
    for (size_t i = 0; i < infos.size(); ++i)
        if (infos[i].id == id)
            return (int) i;
    return -1;
}

const Instrument* SampleBank::get (int index) const noexcept
{
    if (index < 0 || index >= size()) return nullptr;
    return slots[(size_t) index].load (std::memory_order_acquire);
}

void SampleBank::request (int index) noexcept
{
    if (index >= 0 && index < size() && get (index) == nullptr)
        wanted.store (index, std::memory_order_release);
}

const Instrument* SampleBank::loadNow (int index)
{
    if (index < 0 || index >= size()) return nullptr;
    std::lock_guard<std::mutex> lk (loadLock);
    if (auto* done = get (index)) return done;

    const auto& in = infos[(size_t) index];
    auto inst = std::make_unique<Instrument>();
    inst->id = in.id; inst->name = in.name; inst->category = in.category; inst->program = in.program;

    juce::MP3AudioFormat mp3;
    for (auto& z : in.zones)
    {
        // a broken zone is skipped; the instrument still plays from its other zones
        auto* stream = new juce::MemoryInputStream (data + z.off, (size_t) z.len, false);
        std::unique_ptr<juce::AudioFormatReader> reader (mp3.createReaderFor (stream, true));
        if (reader == nullptr || reader->lengthInSamples <= 0) continue;

        const int len = (int) juce::jmin<juce::int64> (reader->lengthInSamples, 30 * 48000);
        const int chans = (int) juce::jmax (1u, reader->numChannels);
        juce::AudioBuffer<float> tmp (chans, len);
        tmp.clear();
        reader->read (&tmp, 0, len, 0, true, chans > 1);

        // mono mix + trim the encoder's leading silence (keeps note onsets tight)
        const float* c0 = tmp.getReadPointer (0);
        // JUCE's decoder keeps the encoder's lead-in (ffmpeg strips it): skip everything below -50 dB of the
        // zone's peak in the first 60 ms, then back off 48 samples so the real attack transient is kept.
        float pk = 0; for (int i = 0; i < len; ++i) pk = juce::jmax (pk, std::abs (c0[i]));
        int start = 0;
        const int limit = juce::jmin (len - 1, (int) (0.06 * (reader->sampleRate > 0 ? reader->sampleRate : 44100.0)));
        while (start < limit && std::abs (c0[start]) < pk * 0.003f) ++start;
        start = juce::jmax (0, start - 48);

        Zone zone;
        zone.key = z.key;
        zone.sampleRate = reader->sampleRate > 0 ? reader->sampleRate : 44100.0;
        zone.audio.setSize (1, len - start + 4);   // +4 guard samples for interpolation
        zone.audio.clear();
        auto* dst = zone.audio.getWritePointer (0);
        for (int i = start; i < len; ++i)
        {
            float s = 0;
            for (int c = 0; c < chans; ++c) s += tmp.getSample (c, i);
            dst[i - start] = s / (float) chans;
        }
        inst->zones.push_back (std::move (zone));
    }

    if (inst->zones.empty()) return nullptr;
    std::sort (inst->zones.begin(), inst->zones.end(), [] (auto& a, auto& b) { return a.key < b.key; });

    const Instrument* ptr = inst.get();
    owned.push_back (std::move (inst));
    slots[(size_t) index].store (ptr, std::memory_order_release);
    return ptr;
}

void SampleBank::run()
{
    while (! threadShouldExit())
    {
        const int w = wanted.exchange (-1);
        if (w >= 0) loadNow (w);
        wait (20);
    }
}
} // namespace pk
