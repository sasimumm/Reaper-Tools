# REAPER extensions

Extensions for [REAPER](https://www.reaper.fm). Each one is its own `reaper_<name>.dylib` in
REAPER's UserPlugins folder and works without the others. macOS only so far.

## ReaTrace

![ReaTrace: notes drawn over a vocal's spectrogram, with the regions and chords lanes above](docs/reatrace.png)

Transcribe a vocal by drawing over its spectrogram. Right-click an audio item and choose **Open in
ReaTrace**. The notes you draw go into MIDI items below the audio, up to four voices, with lyrics.
ReaTrace suggests notes from its own pitch estimator, or from a rough take you played in on a
keyboard, and you accept or redraw them. [Full guide](docs/ReaTrace.md).

## ReaChords

![ReaChords: a chord item above a vocal in the arrange view](docs/reachords.png)

A chord track in the arrange view. **Insert › New Chords Item**, then double-click to type a chord.
Chords stay on their beats when the tempo changes, and ReaTrace shows them in its chords lane.
[Full guide](docs/ReaChords.md).

## Install

There are no prebuilt binaries yet. Build from source (needs Xcode and CMake):

    git submodule update --init
    make deploy

Then restart REAPER. [CONTRIBUTING.md](CONTRIBUTING.md) has the rest of the build.

## Third-party

- Screenshots use Apple's royalty-free loop "Many Miracles Vocal Melody" (Logic Pro / GarageBand).
- [basic-pitch](https://github.com/spotify/basic-pitch) by Spotify, Apache-2.0: its note model
  (`vendor/basic-pitch`, with LICENSE and NOTICE) confirms the note estimator's notes.
- REAPER SDK and WDL/SWELL/EEL2 by Cockos.
