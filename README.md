# sumsynth

Build a sound one sine wave at a time. Sumsynth is an additive instrument with a model waveform, the actual output waveform, and a live FFT spectrum. You can use it as a plugin or open the standalone app.

## A two-minute lesson

1. Start with **Sine**. Hold a low note on the on-screen keyboard or send one from MIDI. The spectrum shows one main peak at the note's frequency.
2. Choose **Square** while holding the note. It still sounds like a sine. Click **Add next** to add harmonic 3 at one-third the fundamental's amplitude. Keep adding harmonics, or click **All**. The amber model waveform flattens into a square and the green FFT gains peaks at odd multiples of the fundamental.
3. Look near a sharp edge. More harmonics make the ripple narrower. The peak overshoot does not disappear, even as the series approaches the square wave. This is the Gibbs phenomenon.
4. Try **Saw** (all harmonics, amplitude `1/n`) and **Triangle** (odd harmonics, amplitude `1/n²`, alternating sign). Drag a harmonic bar below zero to flip that sine by 180°. This can change the waveform without changing that peak's magnitude in the FFT.

The amber model shows two cycles of the current sum for the last-played note, even when idle. The green traces show the actual audio, including any chords, the short volume envelope, and gain. The FFT uses an 8,192-sample Hann window, so it lags slightly and a single frequency occupies more than one bin. High harmonics fade out near half the sample rate to avoid aliasing. Faint bars are outside the current stack. Dragging a faint bar includes it and the harmonics below it. Double-click a bar to zero it. Host projects save the stack and signed levels.

## Install

Once a build is published, download the archive for your platform from [GitHub Releases](../../releases). Start with the standalone app if you don't want to change your DAW setup. These are preview builds without vendor signing or notarization. If your system blocks a build, verify its source and checksum before choosing whether to keep it.

| Platform | Plugin formats | Where to copy the extracted plugin bundle |
| --- | --- | --- |
| macOS (Apple silicon) | VST3, AU | `~/Library/Audio/Plug-Ins/VST3/` or `~/Library/Audio/Plug-Ins/Components/` |
| Windows (x64) | VST3 | `C:\Program Files\Common Files\VST3\` |
| Linux (x64) | VST3 | `~/.vst3/` or your DAW's configured VST3 folder |

Copy the entire `.vst3` or `.component` bundle, then rescan plugins in your DAW. Load **Sumsynth** as an instrument on a MIDI track. On Linux, the app and plugin need the standard ALSA and X11 runtime libraries. In a standalone build, choose an audio output and enable any external MIDI input from the settings menu.

On macOS, browser-downloaded, unsigned and unnotarized plugins may trigger Gatekeeper's "is damaged and can't be opened" warning. After installing, run this in Terminal (adjust the paths if needed), then rescan in your host:

```sh
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/Sumsynth.component ~/Library/Audio/Plug-Ins/VST3/Sumsynth.vst3
```

## Build from source

Use CMake 3.22+ and a C++17 compiler (Xcode Command Line Tools on macOS, Visual Studio with Desktop C++ on Windows). CMake fetches the pinned JUCE source. On Ubuntu install the build dependencies first:

```sh
sudo apt install build-essential cmake pkg-config libasound2-dev libfreetype-dev \
  libfontconfig1-dev libx11-dev libxcomposite-dev libxcursor-dev libxext-dev \
  libxinerama-dev libxrandr-dev libxrender-dev libgl1-mesa-dev
```

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Look in `build/Sumsynth_artefacts/Release/` for the plugin bundles and standalone app. To run only the dependency-free DSP tests, configure with `-DSUMSYNTH_BUILD_PLUGIN=OFF`. CI builds each target, runs the DSP tests and pluginval on VST3, checks the AU with Apple's `auval`, and verifies the archive contents before tag-triggered publishing. That does not replace testing in your own DAW or on your audio device.

Sumsynth is licensed under [AGPL-3.0](LICENSE). Its build and validation setup follows the sibling [Freqmode](https://github.com/instilabs/freqmode) project.
