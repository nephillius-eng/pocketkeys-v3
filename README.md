# PocketKeys v3

PocketKeys rebuilt as a native C++ app: phone instrument, MIDI controller for FL Studio, DJ decks and a small studio.
- The audio runs in C++ on Android's low-latency path (Oboe / AAudio). The UI is drawn with JUCE.
- The same engine code goes into the PocketKeys VST3, so the phone and the plugin sound the same.

**Status: Stage 0–1 (foundation).** See [docs/V3_PLAN.md](docs/V3_PLAN.md) for the stages and quality gates, and [docs/STATUS.md](docs/STATUS.md) for what works today. The shipping phone app is still v2.x in the `pocketkeys-midi` repo until v3 passes the gates.

## Layout
| Folder | What it holds |
|---|---|
| `core/` | Engine code: plain C++17, no JUCE, no allocations on the audio thread. `core/fx/` holds the effects library. |
| `app/` | The JUCE app. `Source/Main.cpp` is shared by Android and desktop. `PocketKeys.jucer` generates `Builds/Android`. |
| `tests/` | Offline tests (`FxTest.cpp`). They write WAV renders to `tests/out/` for listening. |
| `docs/` | Plan, status and reports. |

## Effects in `core/fx`
- **Character:** Bitcrusher, Saturator.
- **Filter:** one-knob DJ filter (low-pass ↔ high-pass).
- **Time and space:** Echo (tempo-synced, ping-pong), Reverb (8-line FDN), Flanger, Chorus, Phaser.
- **Beat FX:** Gater, Roll, Brake.
- **Dynamics:** Compressor, look-ahead Limiter.

Every effect is stereo and allocation-free while processing. Each one is bit-exact at mix 0 and tested for stability, decay to silence and its own behaviour (echo timing, filter slopes, RT60, gate depth, limiter ceiling).

## Build
**Core tests (any OS):**
```bash
cmake -B build -DPK_BUILD_APP=OFF && cmake --build build && ./build/PKFxTest tests/out
```

**Desktop app.** Needs JUCE 8.0.4 in `third_party/JUCE`:
```bash
git clone --depth 1 --branch 8.0.4 https://github.com/juce-framework/JUCE.git third_party/JUCE
cmake -B build && cmake --build build --target PocketKeysApp
```

**Android.** Needs JDK 17, Android SDK 35, NDK 26.2.11394342 and CMake 3.22.1:
```bash
cd app/Builds/Android && ./gradlew assembleRelease
```
The release APK is then signed with the PocketKeys key by `tools/sign_apk.sh`. The key never lives in this repo.

## License
- PocketKeys v3 is released under the GNU AGPLv3, because it is built on JUCE 8 (AGPLv3 / commercial).
- The default instrument samples come from FluidR3 (MIT); see the attribution in the app.
