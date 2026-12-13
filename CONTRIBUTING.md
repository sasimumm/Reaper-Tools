# Contributing

## Build

    git submodule update --init
    make deploy   # builds every extension and copies it to UserPlugins
    make test     # the self-checks

Restart REAPER after deploying. `make help` lists the rest; they wrap the CMake invocations
(in `build/`):

- `make asan`, `make tsan`: the self-checks with sanitizers, in `build-asan/` and `build-tsan/`.
- `make lint`: clang-tidy (from Homebrew's `llvm`; checks in `.clang-tidy`).
- `make format`, `make format-check`: clang-format (also Homebrew's `llvm`; style in `.clang-format`).

Our sources build with strict warnings as errors (`-DREATRACE_WERROR=OFF` to relax), among them
`-Wpedantic`, `-Wconversion`, `-Wsign-conversion`, `-Wdouble-promotion`, `-Wold-style-cast` and
`-Wcomma`; the list is in `CMakeLists.txt`, and vendor code is left out. `make lint` fails on any
clang-tidy finding. libc++'s hardening mode bounds-checks `std::vector`/`std::span`/`std::string`
indexing, also in the extensions.

## Layout

- `src/<extension>/`: one folder per extension, with its own `main.cpp` (the entry point and the
  REAPER API functions it imports).
- `src/shared/`: code the extensions share (`guard.h`: exceptions never reach REAPER).
- `tests/`: self-check programs (`build/*_test`), for the parts that don't need REAPER.
- `vendor/`: REAPER SDK, WDL, basic-pitch.

To add an extension: a folder under `src/`, a `reaper_<name>` MODULE target in `CMakeLists.txt`
(like `reaper_reachords`), and that target in the `deploy` copy. Extensions talk to each other only
through REAPER's API table (`rec->Register("API_Name", fn)` on one side, `plugin_getapi("Name")` on
the other), so either can be installed alone.

### ReaTrace

`src/reatrace/`: `main.cpp` (entry point, voice tracks), `state.h` (the session's shared
state), `model.*` (settings, layout and other REAPER-free logic), `analysis.*` and `settings.*`
(the analysis job and per-item settings), and `dsp/` (spectrogram, pitch contour, note
estimator, basic-pitch; REAPER-free), `notes/` (editing, notes <-> MIDI take sync, lyrics,
commands), `playback/` (previews, the isolate filter), `ui/` (window, painting, panel, toolbar, theme colours).
The build compiles basic-pitch's CoreML model (needs Xcode's `coremlcompiler`); deploy installs it
as `UserPlugins/reatrace/nmp.mlmodelc`.

### ReaChords

`src/reachords/`: `main.cpp` (entry point, the exported API), `chords.*` (the chord item
source, drawing and editing).
