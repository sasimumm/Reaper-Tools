// Editing commands on the active voice's notes: grid snapping, nudge, quantise, suggestions,
// clipboard, loop and split.
#include "notes/commands.h"

#include "analysis.h"
#include "index.h"
#include "notes/lyrics.h"
#include "notes/takesync.h"
#include "playback/preview.h"
#include "shared/platform.h"
#include <array>
#include <filesystem>
#include <fstream>
#include <span>

static const double ONSET_SNAP_RANGE = 0.03; // seconds
static const double MIN_GRID_PX = 10;        // grid lines at least this far apart
static const int SUGGESTION_HIT_SLOP = 2;    // pixels around a suggestion that still hit it

// The suggestions shown: the note estimator's, the contour's segments or the reference tracks'
// notes.
const std::vector<Segment> &suggestions() {
    switch (g_settings.suggestFrom) {
    case FROM_CONTOUR: return g_analysis.segments;
    case FROM_REFERENCE: return g_session.reference;
    default: return g_analysis.estimated;
    }
}

// The voice a suggestion goes to with A: the estimator's assignment; a reference track's place
// among the reference tracks (a single one is the active voice's, past the voices crowded out);
// contour suggestions are the active voice's.
int suggestionVoice(size_t i) {
    if (g_settings.suggestFrom == FROM_REFERENCE && i < g_session.referenceTrack.size()) {
        const int t = g_session.referenceTrack[i];
        if (g_session.referenceTracks == 1) {
            return g_session.voice;
        }
        return t < WINDOW_VOICES ? t : -1;
    }
    if (g_settings.suggestFrom != FROM_ESTIMATOR || i >= g_analysis.estimatedVoice.size()) {
        return g_session.voice;
    }
    return g_analysis.estimatedVoice[i];
}

// --- grid ------------------------------------------------------------------------

// The chosen division in quarter notes (triplet if chosen), or by zoom the finest at least
// MIN_GRID_PX apart; 0 for "measures". Measured at the tempo 200 px into the note area.
double gridStepQN() {
    const double triplet = g_settings.gridTriplets ? 2.0 / 3 : 1;
    if (g_settings.gridDiv == 1) {
        return 0;
    }
    if (g_settings.gridDiv > 1) {
        return 4.0 / g_settings.gridDiv * triplet;
    }
    const double tMid = g_ui.view.t(g_ui.view.x0 + 200);
    const double qn = TimeMap2_timeToQN(NULL, tMid);
    for (double straight : {0.125, 0.25, 0.5, 1.0}) {
        const double step = straight * triplet;
        const double px =
            (TimeMap2_QNToTime(NULL, qn + step) - TimeMap2_QNToTime(NULL, qn)) * g_ui.view.pps;
        if (px >= MIN_GRID_PX) {
            return step;
        }
    }
    return 0;
}

// Nearest grid line to t (seconds), or the nearest measure start when the grid is in measures.
static double snapToGrid(double t) {
    const double qn = TimeMap2_timeToQN(NULL, t);
    const double step = gridStepQN();
    if (step > 0) {
        return TimeMap2_QNToTime(NULL, floor(qn / step + 0.5) * step);
    }
    double ms = 0, me = 0; // start of this measure and the next, QN
    TimeMap_QNToMeasures(NULL, qn, &ms, &me);
    return TimeMap2_QNToTime(NULL, qn - ms < me - qn ? ms : me);
}

// Arrow keys: left/right one grid step (a bar when zoomed out to bars), up/down a semitone.
// Every start and end moves by the same number of quarter notes (a bar: the earliest selected
// note's), so durations stay positive across time signature changes.
void nudgeSelected(int steps, int semitones) {
    const int first = firstSelected();
    if (first < 0) {
        return;
    }
    double step = gridStepQN();
    if (step <= 0) {
        double ms = 0, me = 0;
        TimeMap_QNToMeasures(NULL, TimeMap2_timeToQN(NULL, g_session.ed.notes[idx(first)].start),
                             &ms, &me);
        step = me - ms;
    }
    const auto move = [delta = steps * step](double t) {
        return TimeMap2_QNToTime(NULL, TimeMap2_timeToQN(NULL, t) + delta);
    };
    if (!g_session.ed.nudgeSelected(move, semitones)) {
        return;
    }
    if (semitones != 0) {
        previewPitch(g_session.ed.notes[idx(firstSelected())].pitch);
    }
    commitNotes();
}

// --- quantise -------------------------------------------------------------------------

// Moves selected notes' starts and ends towards the grid by the quantise strength.
void quantiseSelected() {
    if (quantiseNotes(g_session.ed.notes, snapToGrid, g_settings.quantStrength,
                      g_session.ed.minLen)) {
        commitNotes();
    }
}

// --- contour and suggestions -------------------------------------------------------------

// Suggestions can overlap (harmonies), so one is hidden only by a drawn note in any voice at nearly
// the same pitch (within a semitone, for corrected pitches) over a third of its length. Worked out
// for all suggestions at once, with the notes bucketed by pitch, and kept until the notes, the
// suggestions or the item position change; while a note is dragged (not committed yet), each step.
bool covered(size_t i) {
    static std::vector<char> flags;
    static int notesVersion = -1, valVersion = -1, suggestFrom = -1, moves = -1;
    static size_t count = 0;
    static double audioPos = 0;
    const std::vector<Segment> &sug = suggestions();
    const int drag = g_session.ed.active() ? g_session.ed.moves : -1;
    const bool cached = moves == drag && notesVersion == g_session.notesVersion &&
                        valVersion == g_analysis.valVersion &&
                        suggestFrom == g_settings.suggestFrom && count == sug.size() &&
                        audioPos == g_session.audioPos;
    if (cached) {
        return i < flags.size() && flags[i];
    }
    moves = drag;
    notesVersion = g_session.notesVersion;
    valVersion = g_analysis.valVersion;
    suggestFrom = g_settings.suggestFrom;
    count = sug.size();
    audioPos = g_session.audioPos;

    std::array<std::vector<const Note *>, 128> byPitch;
    auto add = [&](std::span<const Note> notes) {
        for (const Note &n : notes) {
            if (n.pitch >= 0 && n.pitch < 128) {
                byPitch[idx(n.pitch)].push_back(&n);
            }
        }
    };
    add(g_session.ed.notes);
    for (int v = 0; v < WINDOW_VOICES; v++) {
        if (v != g_session.voice) {
            add(g_session.others[idx(v)].notes);
        }
    }

    flags.assign(sug.size(), 0);
    for (size_t k = 0; k < sug.size(); k++) {
        const Segment &sg = sug[k];
        const double a = frameTime(sg.f0), b = frameTime(sg.f1 + 1);
        const int lo = std::max(0, static_cast<int>(ceil(sg.pitch - 1)));
        const int hi = std::min(127, static_cast<int>(floor(sg.pitch + 1)));
        for (int q = lo; q <= hi && !flags[k]; q++) {
            for (const Note *n : byPitch[idx(q)]) {
                if (coversSuggestion(*n, a, b, sg.pitch)) {
                    flags[k] = 1;
                    break;
                }
            }
        }
    }
    return i < flags.size() && flags[i];
}

// A suggestion's rect in window pixels: its time span on its rounded pitch's row, at least 2 px
// wide and 3 px high.
Rect segmentRect(const Segment &sg) {
    const int p = static_cast<int>(lround(sg.pitch));
    const int x = static_cast<int>(lround(g_ui.view.x(frameTime(sg.f0))));
    const int y = static_cast<int>(lround(g_ui.view.y(p + 0.5)));
    return {
        x, y, std::max(x + 2, static_cast<int>(lround(g_ui.view.x(frameTime(sg.f1 + 1))))),
        std::max(y + 3, static_cast<int>(lround(g_ui.view.y(p - 0.5))))
    };
}

bool visibleSuggestion(size_t i, const Rect &area, const Rect &rect) {
    if (!g_settings.suggest ||
        (g_settings.suggestFrom == FROM_REFERENCE && g_settings.referenceOpacity <= 0) ||
        rect.r <= area.l || rect.l >= area.r || rect.b <= area.t || rect.t >= area.b) {
        return false;
    }
    const int v = suggestionVoice(i);
    return (v < 0 || !(g_ui.hiddenVoices >> v & 1)) && !covered(i);
}

// The shown, uncovered suggestion at window pixel (x, y), or -1.
int suggestionAt(int x, int y) {
    if (!g_settings.suggest) {
        return -1;
    }
    const int slop = SUGGESTION_HIT_SLOP;
    const std::vector<Segment> &sug = suggestions();
    for (size_t i = 0; i < sug.size(); i++) {
        const Rect rect = segmentRect(sug[i]);
        const bool inside =
            x >= rect.l - slop && x < rect.r + slop && y >= rect.t - slop && y < rect.b + slop;
        if (inside && visibleSuggestion(i, noteArea(), rect)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// The earliest selected note, or -1.
int firstSelected() {
    const std::vector<Note> &notes = g_session.ed.notes;
    int best = -1;
    for (size_t i = 0; i < notes.size(); i++) {
        if (notes[i].sel && (best < 0 || notes[i].start < notes[idx(best)].start)) {
            best = static_cast<int>(i);
        }
    }
    return best;
}

// Nearest onset within ONSET_SNAP_RANGE of t (the later one on a tie), else t.
static double snapToOnsets(double t) {
    const auto &times = g_analysis.snapTimes;
    auto it = std::lower_bound(times.begin(), times.end(), t);
    double best = t, dist = ONSET_SNAP_RANGE;
    if (it != times.end() && *it - t <= dist) {
        best = *it;
        dist = *it - t;
    }
    if (it != times.begin() && t - *(it - 1) < dist) {
        best = *(it - 1);
    }
    return best;
}

// Points the editor's snap at the snap mode chosen in the toolbar.
void setupEditorSnap() {
    if (g_settings.snapMode == SNAP_GRID) {
        g_session.ed.snap = snapToGrid;
    } else if (g_settings.snapMode == SNAP_ONSETS) {
        g_session.ed.snap = snapToOnsets;
    } else {
        g_session.ed.snap = [](double t) { return t; };
    }
    // onsets snap a drawn note's both ends; elsewhere a click repeats the last note's length
    g_session.ed.clickPlaces = g_settings.snapMode != SNAP_ONSETS;

    // copies move by whole grid steps (whole measures when zoomed out), unless snapping is off
    g_session.ed.toQN = [](double t) { return TimeMap2_timeToQN(NULL, t); };
    g_session.ed.fromQN = [](double qn) { return TimeMap2_QNToTime(NULL, qn); };
    if (g_settings.snapMode == SNAP_OFF) {
        g_session.ed.cloneStep = [](double qn) { return qn; };
    } else {
        g_session.ed.cloneStep = [](double dq) {
            double step = gridStepQN();
            if (step <= 0) { // the measure's length where the view is
                double ms = 0, me = 0;
                TimeMap_QNToMeasures(NULL, TimeMap2_timeToQN(NULL, g_ui.view.t(g_ui.view.x0 + 200)),
                                     &ms, &me);
                step = me > ms ? me - ms : 4;
            }
            return floor(dq / step + 0.5) * step;
        };
    }
}

// Suggestion i as a new, solely selected note of the active voice.
void acceptSuggestion(int i) {
    if (i < 0 || i >= static_cast<int>(suggestions().size())) {
        return;
    }
    const Segment &sg = suggestions()[idx(i)];
    const int pitch = static_cast<int>(lround(sg.pitch));
    for (Note &o : g_session.ed.notes) {
        o.sel = false;
    }
    g_session.ed.notes.push_back({frameTime(sg.f0), frameTime(sg.f1 + 1), pitch, true, -1});
    previewPitch(pitch);
    commitNotes();
}

// A: every suggestion in view into its voice, as one undo point. Crowded-out ones (grey) are left.
void acceptVisibleSuggestions() {
    if (!g_settings.suggest) {
        return;
    }
    const Rect n = noteArea();
    std::array<std::vector<Note>, WINDOW_VOICES> byVoice;
    const std::vector<Segment> &sug = suggestions();
    for (size_t i = 0; i < sug.size(); i++) {
        const Segment &sg = sug[i];
        const double a = frameTime(sg.f0), b = frameTime(sg.f1 + 1);
        const int v = suggestionVoice(i);
        if (v < 0 || !visibleSuggestion(i, n, segmentRect(sg))) {
            continue;
        }
        byVoice[idx(v)].push_back({a, b, static_cast<int>(lround(sg.pitch)), false, -1});
    }

    // voices not in the editor have their takes written directly, so they need an undo block of
    // their own; the edited voices' notes go through commitNotes()
    const auto inEditor = [](int v) { return (g_session.editing >> v & 1) != 0; };
    bool others = false;
    for (int v = 0; v < WINDOW_VOICES; v++) {
        others |= !inEditor(v) && !byVoice[idx(v)].empty();
    }
    if (others) {
        Undo_BeginBlock2(NULL);
    }
    bool own = false;
    for (int v = 0; v < WINDOW_VOICES; v++) {
        if (byVoice[idx(v)].empty()) {
            continue;
        }
        if (!inEditor(v)) {
            insertIntoVoice(v, byVoice[idx(v)]);
            continue;
        }
        for (Note nt : byVoice[idx(v)]) {
            nt.voice = v;
            g_session.ed.notes.push_back(nt);
        }
        own = true;
    }
    if (own) {
        commitNotes();
    }
    if (others) {
        Undo_EndBlock2(NULL, "ReaTrace: accept suggested notes", UNDO_STATE_ITEMS);
        UpdateArrange();
        loadOtherVoices(true);
    }
}

// cmd+V pastes notes after a copy here, until other text is copied (the system clipboard's text
// at copy time is remembered; it isn't overwritten). Otherwise it pastes lyrics.
static std::vector<Note> g_noteClip;
static std::string g_noteClipText;

void copyNotes(bool cut) {
    std::vector<Note> clip = g_session.ed.copySelected();
    if (clip.empty()) {
        return;
    }
    g_noteClip = std::move(clip);
    g_noteClipText = clipboardText();
    if (cut && g_session.ed.deleteSelected()) {
        commitNotes();
    }
}

void paste() {
    const std::string text = clipboardText();
    if (g_noteClip.empty() || text != g_noteClipText) {
        pasteLyrics(text);
        return;
    }
    // the first note's start snaps at the edit cursor; the rest keep their beats from it
    g_session.ed.paste(g_noteClip, g_session.ed.snap(GetCursorPosition()));
    commitNotes();
}

// The selected notes into voice v at the same times (lyrics and MIDI properties kept), as one
// undo point; v becomes the edited voice, with them selected.
void moveSelectedToVoice(int v) {
    if (notesStale()) { // the selection may no longer be what the take holds
        loadNotes();
        return;
    }
    std::vector<Note> clip = g_session.ed.copySelected();
    if (std::ranges::all_of(clip, [v](const Note &n) { return noteVoice(n) == v; })) {
        return;
    }
    for (Note &n : clip) {
        n.voice = v;
    }
    double first = clip[0].start;
    for (const Note &n : clip) {
        first = std::min(first, n.start);
    }
    Undo_BeginBlock2(NULL);
    g_session.ed.deleteSelected();
    if (!commitNotes()) { // not deleted here: copying them would duplicate them
        Undo_EndBlock2(NULL, "ReaTrace: move notes to another voice", UNDO_STATE_ITEMS);
        return;
    }
    selectVoice(v);
    g_session.ed.paste(clip, first);
    commitNotes();
    Undo_EndBlock2(NULL, "ReaTrace: move notes to another voice", UNDO_STATE_ITEMS);
}

// The first key signature in the saved project file, read again when the file changes. REAPER
// has no API for the project's key signatures, and how a later one's position is stored isn't
// known yet, so key changes are left out.
static std::optional<std::pair<int, int>> projectKeySig() {
    static std::string lastPath;
    static std::filesystem::file_time_type lastTime;
    static std::optional<std::pair<int, int>> key;
    char path[4096] = "";
    EnumProjects(-1, path, sizeof(path));
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(path, ec);
    if (!*path || ec) {
        return std::nullopt; // not saved yet
    }
    if (path == lastPath && time == lastTime) {
        return key;
    }
    lastPath = path;
    lastTime = time;
    key.reset();
    std::ifstream in(path);
    bool inBlock = false;
    for (std::string line; std::getline(in, line);) {
        const size_t at = line.find_first_not_of(" \t");
        const std::string_view l = at == line.npos ? "" : std::string_view(line).substr(at);
        if (l.starts_with("<KEYSIG")) {
            inBlock = true;
        } else if (inBlock) {
            key = keySigLine(l);
            break;
        }
    }
    return key;
}

bool currentKey(int *root, int *scale, std::string *name) {
    MediaItem_Take *take = midiTake();
    char buf[64] = "";
    if (take && MIDI_GetScale(take, root, scale, buf, sizeof(buf)) && *scale) {
        if (name) {
            *name = buf;
        }
        return true;
    }
    const std::optional<std::pair<int, int>> k = projectKeySig();
    if (!k) {
        return false;
    }
    *root = k->first;
    *scale = k->second;
    if (name) {
        *name = *scale == 0xAB5 ? "major" : *scale == 0x5AD ? "minor" : "";
    }
    return true;
}

// The take as the intervals field opened on it: if it is reloaded meanwhile (edited elsewhere,
// another take), the selection may be other notes, so nothing is added.
static decltype(Session::snapshot) g_intervalsSnapshot;

void beginIntervals() {
    const int first = firstSelected();
    if (first < 0) {
        return;
    }
    if (g_ui.edit) {
        endLyric(true, 0);
    }
    if (!g_ui.intervals) {
        g_ui.intervals = createEditField(g_ui.hwnd, 1002, 120, 20);
    }
    if (!g_ui.intervals) {
        return;
    }
    const Note &nt = g_session.ed.notes[idx(first)];
    const int x = static_cast<int>(lround(g_ui.view.x(nt.start)));
    const int y = static_cast<int>(lround(g_ui.view.y(nt.pitch - 0.5)));
    SetWindowPos(g_ui.intervals, NULL, x, y + 1, 120, 20, SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowText(g_ui.intervals, "");
    g_intervalsSnapshot = g_session.snapshot;
    ShowWindow(g_ui.intervals, SW_SHOW);
    SetFocus(g_ui.intervals);
    redraw();
}

void endIntervals(bool commit) {
    if (!g_ui.intervals) {
        return;
    }
    char buf[256] = "";
    GetWindowText(g_ui.intervals, buf, sizeof(buf));
    const std::optional<IntervalInput> in = parseIntervals(buf);
    if (commit && !in) {
        return; // a typo: keep the field for fixing it
    }
    DestroyWindow(g_ui.intervals);
    g_ui.intervals = NULL;
    SetFocus(g_ui.hwnd);
    if (commit && g_session.snapshot == g_intervalsSnapshot) {
        // the key (C major without one); diatonic intervals count its steps
        int root = 0, scale = 0;
        if (!currentKey(&root, &scale, NULL)) {
            root = scale = 0;
        }
        if (addIntervals(g_session.ed.notes, *in, root, scale)) {
            commitNotes();
        }
    }
    redraw();
}

// Time selection and loop points together, whether or not REAPER links them.
void setSelection(double a, double b) {
    GetSet_LoopTimeRange2(NULL, true, false, &a, &b, false);
    GetSet_LoopTimeRange2(NULL, true, true, &a, &b, false);
}

// R: loop the selected notes' range (else the time selection) from its start; again to stop.
void loopPlay() {
    if (GetPlayState() & 1) { // playing
        OnStopButton();
        return;
    }
    double a = 1e30, b = -1e30;
    for (const Note &nt : g_session.ed.notes) {
        if (nt.sel) {
            a = std::min(a, nt.start);
            b = std::max(b, nt.end);
        }
    }
    if (b <= a) {
        GetSet_LoopTimeRange2(NULL, false, false, &a, &b, false);
    }
    if (b <= a) {
        return;
    }
    setSelection(a, b);
    GetSetRepeat(1);
    SetEditCurPos(a, false, false);
    OnPlayButton();
}

// Split: the note under the mouse at the (snapped) mouse time, else the selected notes there; with
// the mouse outside the notes, the selected notes at the edit cursor.
void splitNotes() {
    const Rect n = noteArea();
    int hit = -1;
    double t = 0;
    if (n.in(g_ui.mouseX, g_ui.mouseY)) {
        g_session.ed.hitTest(g_ui.view, g_ui.mouseX, g_ui.mouseY, &hit);
        const double mouseT = g_ui.view.t(g_ui.mouseX);
        t = (mods() & KEYMOD_ALT) ? mouseT : g_session.ed.snap(mouseT);
    } else {
        t = GetCursorPosition();
    }
    if (g_session.ed.splitAt(t, hit)) {
        commitNotes();
    }
}
