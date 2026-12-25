# PTVST

**A pattern tracker for Windows, as a VST3 plugin and a standalone app, that opens and saves Polyend Tracker projects.**

![The PTVST pattern editor playing a song, with eight tracks side by side](images/pattern.png)

PTVST rebuilds the workflow of the Polyend Tracker on your PC, based on the open source [Tracker Community Edition](https://github.com/polyend/tracker-ce). Start a song in your DAW and finish it on the hardware, or the other way round. With the optional firmware, your Tracker also becomes a controller for the plugin.

PTVST is free. It is an independent project and not affiliated with or endorsed by Polyend.

## Features

- **Pattern editor:** 8 sample tracks and 8 MIDI tracks, up to 128 steps, two effects per step, plus volume and micro-move. Fill with constant, ramped, random or Euclidean values.
- **Tracker projects:** opens and saves complete project folders, with patterns, song, instruments and samples.
- **Instruments:** 48 slots with one-shot, loop, slice, beat slice, wavetable and granular playback, filters, envelopes and LFOs.
- **Sample editor:** 17 effects, among them time stretch, compressor, EQ, delay and bitcrusher. Your original files are never changed.
- **Song mode, mixer and performance effects,** operated like on the Tracker.
- **In the DAW:** follows tempo and position, sends the MIDI tracks to the host, and offers a separate stereo output for each of the eight sample tracks. Switch them on in your DAW; until then all tracks play on Main. Delay and reverb always play on Main.
- **Import:** MOD, IT, MTP, PTI, MTI and WAV, also by drag and drop. Drop a MIDI file on a track to replace its notes.
- **Export:** Tracker project, instruments (PTI), samples, stems and a full song mixdown (WAV).

| Song mode | Mixer | Sample slices |
| :-: | :-: | :-: |
| ![Song mode with a block for each track and pattern](images/song.png) | ![Mixer with level meters, volume and panning](images/mixer.png) | ![A drum break cut into eight slices](images/slices.png) |

## Installation

You need 64-bit Windows and, for the plugin, a DAW that loads VST3 instruments.

### Plugin

1. Download [`PTVST_0.39.1.vst3`](vst3/PTVST_0.39.1.vst3).
2. Close your DAW and copy the file to `C:\Program Files\Common Files\VST3`. Remove any older PTVST version there.
3. Start the DAW, rescan the plugins if necessary, and add **PTVST** as an instrument.

To mix the tracks separately, switch on the extra outputs in your DAW. In Studio One, open the console, show the instrument list and click the name **PTVST**.

### Standalone app

1. Download `PTVST.exe` from the [latest release](https://github.com/crypticbliss81/PTVST/releases/latest).
2. Start it. There is nothing to install. If Windows SmartScreen shows a warning, choose **More info > Run anyway**.
3. Choose your audio driver and output under **EDIT > Preferences > Audio**. WASAPI, ASIO and WaveOut are supported.

## First steps

1. Choose **FILE > Open project...** and pick the `project.mt` of a Tracker project, or drop WAV files on the window to start from scratch.
2. Press `Esc` to turn on record mode. A red frame appears.
3. Move the cursor to a note column and play notes on the PC keyboard.
4. Press `Space` to play and stop.

Keep a backup of your projects. PTVST is still under development.

| Key | Action |
| --- | --- |
| `Space` | Play / stop |
| `Esc` | Record mode on / off |
| `+` / `-` | Octave up / down |
| `Shift` + arrows | Select steps |
| `Ctrl+C` / `Ctrl+X` / `Ctrl+V` | Copy / cut / paste |
| `Ctrl+Z` | Undo |
| `Ctrl+Up` / `Ctrl+Down` | Previous / next instrument |
| `Ctrl+PgUp` / `Ctrl+PgDn` | Previous / next pattern |
| Hold `Alt` / `AltGr` | Pick an instrument / effect |
| `Ctrl+F` | Fill |
| `Ctrl+M` | Show micro-move and volume |
| `F1` | Pattern |
| `F2` | Instrument parameters, again for effects |
| `F3` | Sample loader |
| `F4` | Sample editor, again for sample playback |
| `F5` | Envelopes |
| `F6` | Mixer |
| `F7` | Performance |
| `F8` | Project config |
| `F9` | Song mode |

In a DAW, click the PTVST window first. `F1` to `F9` then go to PTVST instead of the DAW.

## Using the Tracker as a controller

This part is optional. The included firmware is Tracker CE 1.2.0b with an added **VST mode**. In this mode, the buttons, pads and encoder of the Tracker control PTVST over USB. The Tracker sends no audio in VST mode.

> [!WARNING]
> The firmware is only for the original Polyend Tracker, not for the Tracker Mini or Tracker+. Custom firmware is installed at your own risk and may affect your warranty. Back up your SD card first.

1. Copy [`PolyendTracker_VST_1.2.0b.ptf`](Firmware/PolyendTracker_VST_1.2.0b.ptf) to the `Firmware` folder on the Tracker's SD card.
2. On the Tracker, open **Config > Firmware > Firmware update**, select the file and confirm.
3. Connect the Tracker by USB and choose **HARDWARE > VST mode** in PTVST.

**HARDWARE > Card as drive** opens the SD card as a Windows drive, so you can copy projects without removing it. Press Power on the Tracker to leave VST mode.

To go back, install another firmware the same way. If the Tracker no longer starts, follow the [recovery steps of the Tracker CE](https://github.com/polyend/tracker-ce#4-flashing-on-hardware--emergency-recovery).

## Known limits

- Studio One does not pass on clips dragged from the arrangement to plugin windows. Export the clip as a MIDI file and drop that on a track.
- A track plays one note at a time. Of a chord in a MIDI file, only the highest note is kept.
- The audio engine follows the Tracker CE closely in many places, but does not sound identical.
- The synth engines of the Tracker CE are not included.
- Module import reads up to 8 tracks. Arpeggio, vibrato, volume slides and compressed IT samples are skipped. XM and S3M files are not supported.
- Tempo effects in a pattern only apply when PTVST sets the tempo itself, not when it follows a DAW.

## Building from source

The compiler is not part of the repository. Unpack [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) to `sources\toolchain\llvm-mingw-20261202-ucrt-x86_64`, then run this in the project folder:

```powershell
powershell -ExecutionPolicy Bypass -File sources\build_windows.ps1
```

This creates `PTVST.exe`, the plugin folder `PTVST.vst3` and the single-file plugin `PTVST_<version>.vst3`. The source of the firmware is in [`sources/firmware/tracker-ce`](sources/firmware/tracker-ce).

## License and credits

- Parts of PTVST and the firmware come from the Polyend Tracker Community Edition, under its [MIT license with a commercial clone restriction](license/LICENSE-TRACKER-CE.txt). PTVST must therefore not be sold.
- The VST3 C interface is by Steinberg, under the [MIT license](license/LICENSE-VST3.txt).
- Polyend is a trademark of Polyend Sp. z o.o. VST and ASIO are trademarks of Steinberg Media Technologies GmbH.

© 2026 Cryptic Bliss
