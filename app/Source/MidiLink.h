#pragma once
// MIDI out to the PC: Android/desktop MIDI devices (USB, Bluetooth) through JUCE, and the Wi-Fi bridge
// (bridge.py on the PC, raw MIDI bytes over a WebSocket at ws://<pc>:8000/ws). Audio-thread safe producer side.
#include <JuceHeader.h>

namespace pk
{
class MidiLink : private juce::Thread
{
public:
    MidiLink() : juce::Thread ("pk-midi") { startThread (juce::Thread::Priority::high); }
    ~MidiLink() override { stopThread (1500); }

    /** Real-time safe: queue up to 3 bytes. */
    void send (uint8_t a, uint8_t b, uint8_t c) noexcept
    {
        const auto w = fifo.write (1);
        if (w.blockSize1 > 0) buf[(size_t) w.startIndex1] = { a, b, c };
    }
    void noteOn (int ch, int note, float vel) noexcept { send ((uint8_t) (0x90 | (ch & 15)), (uint8_t) (note & 127), (uint8_t) juce::jlimit (1, 127, (int) (vel * 127))); }
    void noteOff (int ch, int note) noexcept { send ((uint8_t) (0x80 | (ch & 15)), (uint8_t) (note & 127), 0); }
    void cc (int ch, int num, int val) noexcept { send ((uint8_t) (0xB0 | (ch & 15)), (uint8_t) (num & 127), (uint8_t) juce::jlimit (0, 127, val)); }
    void bend (int ch, float v) noexcept { const int x = juce::jlimit (0, 16383, (int) ((v + 1.0f) * 8191.5f)); send ((uint8_t) (0xE0 | (ch & 15)), (uint8_t) (x & 127), (uint8_t) (x >> 7)); }
    void panic() noexcept { for (int ch = 0; ch < 16; ++ch) { cc (ch, 123, 0); cc (ch, 120, 0); } }

    // ---- message thread ----
    juce::Array<juce::MidiDeviceInfo> devices() const { return juce::MidiOutput::getAvailableDevices(); }
    bool openDevice (const juce::String& id)
    {
        auto o = juce::MidiOutput::openDevice (id);
        const juce::ScopedLock sl (lock); out = std::move (o); deviceName = out ? out->getName() : juce::String();
        return out != nullptr;
    }
    void closeDevice() { const juce::ScopedLock sl (lock); out.reset(); deviceName = {}; }
    void connectWifi (const juce::String& host) { const juce::ScopedLock sl (lock); wsHost = host.trim(); wsWanted = wsHost.isNotEmpty(); wsRetry = 0; dropSocket(); }
    void disconnectWifi() { const juce::ScopedLock sl (lock); wsWanted = false; dropSocket(); }
    juce::String status() const
    {
        const juce::ScopedLock sl (lock);
        juce::StringArray s;
        if (out) s.add ("USB/BT: " + deviceName);
        if (wsWanted) s.add (wsUp ? "Wi-Fi: " + wsHost : "Wi-Fi: connecting " + wsHost);
        return s.isEmpty() ? juce::String ("no MIDI out") : s.joinIntoString ("  |  ");
    }
    bool connected() const { const juce::ScopedLock sl (lock); return out != nullptr || wsUp; }

private:
    struct Msg { uint8_t a, b, c; };
    void run() override
    {
        juce::MemoryBlock frame;
        while (! threadShouldExit())
        {
            juce::String host;
            { const juce::ScopedLock sl (lock); if (wsWanted && ! wsUp && juce::Time::getMillisecondCounter() > wsRetry) { host = wsHost; wsRetry = juce::Time::getMillisecondCounter() + 2000; } }
            if (host.isNotEmpty())   // connect outside the lock so the UI never waits on the network
                if (auto s = openSocket (host)) { const juce::ScopedLock sl (lock); if (wsWanted && wsHost == host) { sock = std::move (s); wsUp = true; } }
            const int ready = fifo.getNumReady();
            if (ready == 0) { wait (1); continue; }
            const auto r = fifo.read (ready);
            auto handle = [&] (int start, int count)
            {
                for (int i = 0; i < count; ++i)
                {
                    const auto& m = buf[(size_t) (start + i)];
                    const int len = (m.a & 0xF0) == 0xC0 || (m.a & 0xF0) == 0xD0 ? 2 : 3;
                    const juce::ScopedLock sl (lock);
                    if (out) out->sendMessageNow (juce::MidiMessage (m.a, m.b, m.c));
                    if (wsUp) sendFrame (&m.a, (size_t) len);
                }
            };
            handle (r.startIndex1, r.blockSize1); handle (r.startIndex2, r.blockSize2);
        }
    }
    static std::unique_ptr<juce::StreamingSocket> openSocket (const juce::String& wsHost)
    {
        auto s = std::make_unique<juce::StreamingSocket>();
        if (! s->connect (wsHost, 8000, 1500)) return nullptr;
        const juce::String key = juce::Base64::toBase64 (juce::Uuid().getRawData(), 16);
        const juce::String req = "GET /ws HTTP/1.1\r\nHost: " + wsHost + ":8000\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                                 "Sec-WebSocket-Key: " + key + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
        s->write (req.toRawUTF8(), (int) req.getNumBytesAsUTF8());
        char resp[1024] = {}; int got = 0;
        for (int tries = 0; tries < 30 && got < (int) sizeof (resp) - 1; ++tries)
        {
            if (s->waitUntilReady (true, 100) != 1) continue;
            const int n = s->read (resp + got, (int) sizeof (resp) - 1 - got, false);
            if (n <= 0) break; got += n;
            if (juce::String (resp).contains ("\r\n\r\n")) break;
        }
        if (! juce::String (resp).startsWith ("HTTP/1.1 101")) return nullptr;
        return s;
    }
    void sendFrame (const uint8_t* data, size_t len)
    {
        uint8_t f[16]; const uint32_t mask = juce::Random::getSystemRandom().nextInt();
        f[0] = 0x82; f[1] = (uint8_t) (0x80 | len);   // FIN + binary, masked, short payload
        std::memcpy (f + 2, &mask, 4);
        for (size_t i = 0; i < len; ++i) f[6 + i] = data[i] ^ ((const uint8_t*) &mask)[i & 3];
        if (sock->write (f, (int) (6 + len)) < 0) dropSocket();
    }
    void dropSocket() { if (sock) sock->close(); sock.reset(); wsUp = false; }

    juce::AbstractFifo fifo { 1024 };
    std::array<Msg, 1024> buf {};
    juce::CriticalSection lock;
    std::unique_ptr<juce::MidiOutput> out;
    juce::String deviceName, wsHost;
    std::unique_ptr<juce::StreamingSocket> sock;
    bool wsWanted = false, wsUp = false;
    juce::uint32 wsRetry = 0;
};
} // namespace pk
