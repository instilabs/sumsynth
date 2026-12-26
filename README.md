# sumsynth
An additive synthesis instrument for learning how harmonics make a waveform.

## Install

Copy the complete plugin bundle to your host's plugin folder. On macOS, use `~/Library/Audio/Plug-Ins/VST3` for VST3 or `~/Library/Audio/Plug-Ins/Components` for AU.

On macOS, browser-downloaded, unsigned and unnotarized plugins may trigger Gatekeeper's "is damaged and can't be opened" warning. After installing, run this in Terminal (adjust the paths if needed), then rescan in your host:

```sh
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/Sumsynth.component ~/Library/Audio/Plug-Ins/VST3/Sumsynth.vst3
```
