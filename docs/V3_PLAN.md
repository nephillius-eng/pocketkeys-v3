# PocketKeys v3: native C++ rebuild (stages and quality gates)

Status is tracked in `docs/STATUS.md`.

## Context
The feedback on v2.5 is that the app is shallow and cluttered:
- 8 thin pages, with text at 6.5–9 px and buttons about half of Android's 48 dp minimum;
- no DJ effects at all;
- the "synth" is a General MIDI sample player (40 kbps MP3s);
- the MIDI controller lacks basics: scale lock, chords, arpeggiator, Bluetooth MIDI.

It runs as HTML/JS inside a WebView, which caps both latency and DSP power. The research is in `pocketkeys-midi/docs/RESEARCH_V3.md`.

**Decision.** Rebuild the app entirely in **C++ with JUCE**, both audio and UI:
- sound through Oboe/AAudio;
- UI drawn on the GPU with OpenGL;
- the same C++ core as the `pocketkeys-vst` plugin, so the phone and FL Studio sound identical.

The app's size doesn't matter, so it can ship HQ multi-velocity samples and, later, an on-device AI stem model.

**Hard constraints carried over from the master spec and memory:**
- Same package `com.pocketkeys.midi` and the same keystore, `android/keystore/pocketkeys.jks` (cert d6d1c2ea…). The new app installs over v2.5.x, and the keystore is never regenerated or committed.
- User projects and takes are migrated, never dropped.
- No debug flags in release builds.
- No reckless cut-over: v2.5.x stays the shipping app until v3 passes the gates.
- JUCE is AGPLv3, which is fine because the repo is public and open source. Add the LICENSE and notices.

## Toolchain facts found
- **Android SDK:** at `/opt/homebrew/share/android-commandlinetools` (build-tools, platforms, emulator). **No NDK and no CMake** are installed yet. Gradle isn't installed either; the current `android/build.sh` uses aapt2/d8 directly.
- **JUCE 8.0.4:** in `pocketkeys-vst/third_party/JUCE`. JUCE's CMake API does **not support Android**, so Android builds come from a **Projucer**-generated Gradle project; Projucer is built from `JUCE/extras/Projucer`.
- **Reusable C++ in `pocketkeys-vst/Source/`:**
  - `SampleBank.*`: lock-free bank, MP3 decode, lead-in trim;
  - `SamplerEngine.*`: 32 voices, Hermite interpolation, SVF filter, CC handling;
  - `PluginProcessor.*`: APVTS state.
- **Reusable tests:** `Tests/RenderTest.cpp` (17 offline checks) and `Tests/HostTest.cpp`.
- **Pack format:** `tools/pack_samples.py` (PKB1).

## Repo layout
New monorepo folder `pocketkeys-v3/`, a new public repo `pocketkeys-v3`; the VST becomes a target of it later:
```
core/        C++ shared engine (no UI): engines, fx, dj, seq, midi-logic, project model
app/         JUCE GUI app (Android + desktop standalone for fast dev on the Mac)
plugin/      VST3/Standalone wrapper around core (replaces pocketkeys-vst/Source)
android/     Projucer-generated Gradle project + signing config pointing at existing keystore
content/     sample packs, wavetables, IRs, presets (git LFS or release assets)
tests/       offline render tests, unit tests, perf/soak tests, UI size lint
tools/       pack builders, migration exporter
```

## Stages
Each stage ends in a tagged build plus a report.

### Stage 0: Foundation, and protecting user data
1. **Install the toolchain:**
   - `sdkmanager "ndk;27.x" "cmake;3.30.x"`;
   - build Projucer from `third_party/JUCE/extras/Projucer`;
   - use a Gradle wrapper, which the generated project brings.
2. **Hello-world proof on the S25 and the emulator.** A JUCE app with an Oboe stream (`JUCE_USE_ANDROID_OBOE=1`) plays a sine. It's signed with the existing keystore through a Gradle `signingConfig` that reads `PK_KS_PASS` / `keystore/password.txt`. Check that `apksigner verify --print-certs` shows the same SHA-256.
3. **Release v2.6 of the WebView app.** It adds a "Backup / migrate" step that writes all `pk2.*` localStorage and IndexedDB data (projects, takes, settings) to `filesDir/pk-migrate/` as JSON plus WAV files. The Java bridge gets a `writeFile` method for this. v3 imports from that folder on first launch.
4. **CI:** GitHub Actions builds the Android APK, desktop, VST3 on Windows/Mac, and runs the tests.

### Stage 1: Audio core (`core/`)
- **Engine graph:** voices, then per-track insert FX, then sends (reverb, delay), then the master (EQ, compressor, limiter).
- **Real-time safety:** no allocations or locks on the audio thread, and parameters go through atomics or a lock-free FIFO.
- **Port and generalise** `SampleBank` and `SamplerEngine`, adding multi-velocity zones, round-robin and release samples.
- **FX library**, shared by tracks and DJ:
  - reverb (algorithmic and convolution IR), delay/echo (BPM-synced), chorus, flanger, phaser;
  - bitcrusher/decimator, distortion/saturation, filter (LP/HP/BP, resonant, sweep), gater/trans, beat roll/stutter, brake/backspin;
  - EQ3, compressor, limiter.
- **Tests:** extend RenderTest with THD at 0 drive, per-FX golden renders, denormal and NaN guards, and a CPU budget test.

### Stage 2: Instruments
1. **VA subtractive synth:**
   - 2 oscillators plus a sub, unison/detune, PolyBLEP anti-aliasing;
   - a ladder or SVF filter with its own envelope;
   - 2 LFOs, glide, mono/poly.
2. **Drum machine:** synthesized 808/909-style voices plus sample slots.
3. **Wavetable synth** with morphing, and an **FM synth** with 4 operators and preset algorithms.
4. **Mod matrix and presets:** about 40 presets per engine, all saved in the project.
5. **Content:**
   - an HQ piano from Salamander Grand (CC-BY);
   - orchestral and drums from VSCO2 CE (CC0);
   - the existing FluidR3 set as GM fallback;
   - attribution in an About screen.

### Stage 3: MIDI and performance
- **Connections:**
  - USB and **Bluetooth LE MIDI** through JUCE's Android MIDI support;
  - Wi-Fi to the PC via `bridge.py`: v3 speaks the same WebSocket protocol, so loopMIDI and the FL script keep working unchanged.
- **PLAY features:** scale lock, chord mode (one pad per scale degree), arpeggiator (patterns, rate, gate, octaves), strum, note repeat, velocity curves, and pressure/slide expression (MPE-capable).
- **CONTROL mode:** user-editable layouts with FL Studio templates. Keep CC102–113 so `fl_script/device_PocketKeys.py` still works.

### Stage 4: UI system and 4 modes
- **Design system:**
  - one `LookAndFeel` with original visual design, not copies of any brand;
  - text at least 12 sp, touch targets at least 48 dp, and about 12 primary controls per screen;
  - OpenGL rendering at 120 Hz on the S25, with haptics through JNI.
- **Modes:**
  1. **PLAY:** keys or pads plus performance tools.
  2. **CONTROL:** FL controller.
  3. **DJ.**
  4. **STUDIO:** pattern, song and export.
- Sound settings and the mixer become slide-up panels, not pages.
- **UI lint test:** walk the component tree and fail on any text or touch target below the minimum.

### Stage 5: DJ
- **Decks:**
  - decoding through Android MediaCodec (JUCE `AndroidAudioFormat`) for MP3, AAC/M4A, FLAC, OGG and WAV;
  - time-stretch and key lock with Signalsmith Stretch (MIT);
  - BPM and beatgrid detection, colored waveforms.
- **FX unit per deck:** an XY pad (amount and beat length), beat-synced, using the Stage 1 FX.
- **Pads:** 8 large pads per deck in modes Hot cue, Loop (1/8 to 32 beats, halve/double), Roll and Sampler.
- **Quantize**, and **pre-cue**: split mono output or a USB interface.

### Stage 6: Studio
- Pattern and song sequencer with sample-accurate timing in `core/`.
- Recording, WAV export and share.
- A **versioned project format** that backs up before any migration, plus an importer for v2.6 migration data.
- Undo/redo.

### Stage 7: Stems (AI)
ONNX Runtime Mobile with a Demucs-class stem model (MIT weights, roughly 100–300 MB) for vocals, drums, bass and other. It runs offline, analysing each track when it's loaded; per-stem FX and faders go on the DJ page.

### Stage 8: Release v3.0
- Pass the quality gates below and the S25 real-device checklist.
- Upgrade-install over v2.6 with data imported.
- Publish to GitHub Releases. v2.6 stays available.

## Quality gates
Every release must pass all of these.

| Gate | Target | How it's measured |
|---|---|---|
| Latency | ≤ 20 ms round-trip on the S25, touch-to-sound ≤ 30 ms | OboeTester plus an in-app loopback test |
| Stability | 0 xruns in a 30-minute soak at 32 voices + FX + 2 DJ decks; 0 crashes | soak test logging underruns |
| CPU | < 40 % of one big core at that load | in-app profiler |
| Sound | master THD ≤ −90 dB at drive 0; pitch within ±2 cents; no clicks on voice steal | RenderTest suite |
| UI | no text < 12 sp, no target < 48 dp, 120 fps scroll and animation | UI lint plus frame timing |
| Data | v2.6 projects and takes import 1:1; project schema round-trip | migration test fixtures |
| Startup | cold start < 2 s with HQ packs streamed lazily | timestamp log |
| Release hygiene | same signing cert, no debuggable flag, licenses and attributions present | `apksigner`, `aapt dump badging`, grep |

Test results are reported honestly: emulator or desktop runs are never claimed as checks on the real device.

