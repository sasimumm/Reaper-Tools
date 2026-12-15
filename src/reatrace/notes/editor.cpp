// Note editing gestures (draw, move, resize, marquee) and editing commands on a note list.
#include "notes/editor.h"

#include "index.h"
#include <algorithm>
#include <cctype>
#include <span>
#include <tuple>

// Hit zones, only inside the note (the space around it draws): 9 px edge zones resize, notes
// narrower than 18 px can only be moved, and a drag starts after 3 px.
static const double EDGE = 9, MIN_EDGE_WIDTH = 18, DRAG_THRESHOLD = 3;
// Shift while moving locks to the axis the drag mostly went along once it passes this (DrawScribe).
static const double AXIS_LOCK_THRESHOLD = 10;

// Keeps a pitch within MIDI's 0..127.
static int clampPitch(int pitch) { return std::max(0, std::min(127, pitch)); }

NoteEditor::Hit NoteEditor::hitTest(const ViewMap &v, double x, double y, int *noteIndex) const {
    // last drawn is on top
    for (int i = static_cast<int>(notes.size()) - 1; i >= 0; i--) {
        const Note &n = notes[idx(i)];
        const double x0 = v.x(n.start), x1 = v.x(n.end);
        const double y0 = v.y(n.pitch + 0.5), y1 = v.y(n.pitch - 0.5);
        if (x < x0 || x > x1 || y < y0 || y > y1) {
            continue;
        }
        if (noteIndex) {
            *noteIndex = i;
        }
        if (x1 - x0 < MIN_EDGE_WIDTH) {
            return BODY;
        }
        if (x < x0 + EDGE) {
            return LEFT;
        }
        if (x > x1 - EDGE) {
            return RIGHT;
        }
        return BODY;
    }
    return NONE;
}

void NoteEditor::mouseDown(const ViewMap &v, double x, double y, int mods) {
    downX = curX = x;
    downY = curY = y;
    changed = false;
    axis = AXIS_FREE;
    orig = notes;
    cmdPress = false;
    beforeClone.clear();

    int i = -1;
    Hit h = hitTest(v, x, y, &i);
    if (h == NONE) {
        mode = (mods & KEYMOD_SHIFT) ? MARQUEE : PENDING_DRAW;
        cmdMarquee = (mods & KEYMOD_CMD) != 0;
        return;
    }
    if (mods & KEYMOD_CMD) {
        cmdPress = true;
        anchor = i;
        dragHit = BODY; // a clone drag moves, even from an edge
        mode = PENDING_DRAG;
        return;
    }

    // pressing an unselected note selects just it; a selected one keeps the selection (to drag it)
    if (!notes[idx(i)].sel) {
        for (Note &n : notes) {
            n.sel = false;
        }
        notes[idx(i)].sel = true;
        changed = true;
        orig = notes;
    }
    anchor = i;
    dragHit = h;
    mode = PENDING_DRAG;
}

void NoteEditor::mouseMove(const ViewMap &v, double x, double y, int mods) {
    curX = x;
    curY = y;
    moves++;
    const bool past = fabs(x - downX) >= DRAG_THRESHOLD || fabs(y - downY) >= DRAG_THRESHOLD;
    auto sn = [&](double t) { return (mods & KEYMOD_ALT) ? t : snap(t); };

    // past the drag threshold, a pending gesture starts
    if (mode == PENDING_DRAW && past) {
        for (Note &n : notes) {
            n.sel = false;
        }
        const double t = sn(v.t(downX));
        notes.push_back({t, t + minLen, clampPitch(v.pitchAt(downY)), true, -1});
        drawIndex = static_cast<int>(notes.size()) - 1;
        mode = DRAW;
    }
    if (mode == PENDING_DRAG && past && cmdPress) {
        // clone: the selection and the pressed note get copies, which are selected and move
        beforeClone = orig;
        notes = orig;
        notes[idx(anchor)].sel = true;
        const size_t count = notes.size();
        for (size_t i = 0; i < count; i++) {
            if (!notes[i].sel) {
                continue;
            }
            Note c = notes[i];
            c.idx = c.lyricIdx = -1;
            notes[i].sel = false;
            if (static_cast<int>(i) == anchor) {
                anchor = static_cast<int>(notes.size());
            }
            notes.push_back(c);
        }
        orig = notes;
        changed = true;
    }
    if (mode == PENDING_DRAG && past) {
        mode = dragHit == LEFT ? RESIZE_L : dragHit == RIGHT ? RESIZE_R : MOVE;
    }

    const double dtRaw = v.t(x) - v.t(downX); // seconds since mouse down, unsnapped
    if (mode == DRAW) {
        Note &n = notes[idx(drawIndex)];
        const double a = sn(v.t(downX));
        const double b = sn(v.t(x));
        n.start = std::min(a, b);
        n.end = std::max(std::max(a, b), n.start + minLen);
    } else if (mode == MOVE) {
        const double ax = fabs(x - downX), ay = fabs(y - downY);
        if (!(mods & KEYMOD_SHIFT)) {
            axis = AXIS_FREE;
        } else if (axis == AXIS_FREE && (ax > AXIS_LOCK_THRESHOLD || ay > AXIS_LOCK_THRESHOLD)) {
            axis = ax >= ay ? AXIS_TIME : AXIS_PITCH;
        }
        // the anchor's start snaps; every selected note moves by the same amount (copies: the
        // same number of quarter notes, in whole clone steps)
        const Note &a = orig[idx(anchor)];
        const bool clone = !beforeClone.empty();
        double dt = 0, dq = 0;
        if (axis != AXIS_PITCH && clone) {
            dq = toQN(a.start + dtRaw) - toQN(a.start);
            dq = (mods & KEYMOD_ALT) ? dq : cloneStep(dq);
        } else if (axis != AXIS_PITCH) {
            dt = sn(a.start + dtRaw) - a.start;
        }
        const int dp = axis == AXIS_TIME ? 0 : v.pitchAt(y) - v.pitchAt(downY);
        const auto move = [&](double t) { return clone ? fromQN(toQN(t) + dq) : t + dt; };
        for (size_t i = 0; i < notes.size(); i++) {
            if (orig[i].sel) {
                notes[i].start = move(orig[i].start);
                notes[i].end = move(orig[i].end);
                notes[i].pitch = clampPitch(orig[i].pitch + dp);
            }
        }
    } else if (mode == RESIZE_R || mode == RESIZE_L) {
        // the anchor's edge snaps; every selected note's edge moves by the same amount
        const Note &a = orig[idx(anchor)];
        const double edge = mode == RESIZE_R ? a.end : a.start;
        const double dt = sn(edge + dtRaw) - edge;
        for (size_t i = 0; i < notes.size(); i++) {
            if (!orig[i].sel) {
                continue;
            }
            // an edge stops at the next (or previous) note of its pitch: MIDI can't overlap them
            const Note &o = orig[i];
            double next = 1e300, prev = -1e300;
            for (size_t j = 0; j < orig.size(); j++) {
                const Note &q = orig[j];
                if (j == i || q.voice != o.voice || q.pitch != o.pitch || q.chan != o.chan) {
                    continue;
                }
                if (q.start > o.start) {
                    next = std::min(next, q.start);
                } else if (q.start < o.start && q.end <= o.start) {
                    // one already overlapping o is cut on commit instead: stopping at its end
                    // could put o's start past its own end
                    prev = std::max(prev, q.end);
                }
            }
            if (mode == RESIZE_R) {
                notes[i].end = std::min(std::max(o.start + minLen, o.end + dt), next);
            } else {
                notes[i].start = std::max(std::min(o.end - minLen, o.start + dt), prev);
            }
        }
    } else if (const std::optional<Box> r = marquee()) {
        // cmd+marquee adds to the selection made before it
        for (size_t i = 0; i < notes.size(); i++) {
            const Note &n = notes[i];
            const bool in = v.x(n.end) >= r->x0 && v.x(n.start) <= r->x1 &&
                            v.y(n.pitch - 0.5) >= r->y0 && v.y(n.pitch + 0.5) <= r->y1;
            notes[i].sel = in || (cmdMarquee && orig[i].sel);
        }
    }
}

bool NoteEditor::mouseUp(const ViewMap &v, double x, double y, int mods) {
    if (mode != IDLE) {
        mouseMove(v, x, y, mods);
    }

    if (mode == PENDING_DRAW) {
        // click on empty space
        for (Note &n : notes) {
            changed |= n.sel;
            n.sel = false;
        }
        if (lastLen > 0 && (clickPlaces || (mods & KEYMOD_ALT))) {
            const double t = (mods & KEYMOD_ALT) ? v.t(downX) : snap(v.t(downX));
            notes.push_back({t, t + lastLen, clampPitch(v.pitchAt(downY)), true, -1});
            changed = true;
        }
    } else if (mode == PENDING_DRAG && cmdPress) {
        Note &n = notes[idx(anchor)];
        n.sel = !n.sel;
        changed = true;
    } else if (mode == PENDING_DRAG) {
        // click on an already selected note: select just it
        for (size_t i = 0; i < notes.size(); i++) {
            const bool sel = static_cast<int>(i) == anchor;
            changed |= notes[i].sel != sel;
            notes[i].sel = sel;
        }
    } else if (mode != IDLE) {
        for (size_t i = 0; i < notes.size(); i++) {
            const Note &n = notes[i];
            if (i >= orig.size() || n.start != orig[i].start || n.end != orig[i].end ||
                n.pitch != orig[i].pitch || n.sel != orig[i].sel) {
                changed = true;
            }
        }
    }

    if (const int last = drawIndex >= 0 ? drawIndex : anchor; last >= 0) {
        lastLen = notes[idx(last)].end - notes[idx(last)].start;
    }
    mode = IDLE;
    anchor = drawIndex = -1;
    return changed;
}

void NoteEditor::cancel() {
    if (mode != IDLE) {
        notes = beforeClone.empty() ? orig : beforeClone;
    }
    mode = IDLE;
    anchor = drawIndex = -1;
}

bool NoteEditor::deleteSelected() {
    bool any = false;
    for (size_t i = notes.size(); i-- > 0;) {
        if (!notes[i].sel) {
            continue;
        }
        if (notes[i].idx >= 0) {
            deleted.push_back(notes[i].idx);
        }
        notes.erase(notes.begin() + static_cast<std::ptrdiff_t>(i));
        any = true;
    }
    return any;
}

bool NoteEditor::clearLyrics() {
    bool any = false;
    for (Note &n : notes) {
        if (n.sel && !n.lyric.empty()) {
            n.lyric.clear();
            any = true;
        }
    }
    return any;
}

bool NoteEditor::selectAll(bool sel) {
    bool any = false;
    for (Note &n : notes) {
        any |= n.sel != sel;
        n.sel = sel;
    }
    return any;
}

bool NoteEditor::deleteAt(const ViewMap &v, double x, double y) {
    int i = -1;
    if (hitTest(v, x, y, &i) == NONE) {
        return false;
    }
    if (notes[idx(i)].idx >= 0) {
        deleted.push_back(notes[idx(i)].idx);
    }
    notes.erase(notes.begin() + i);
    return true;
}

std::vector<Note> NoteEditor::copySelected() const {
    std::vector<Note> out;
    for (const Note &n : notes) {
        if (n.sel) {
            Note c = n;
            c.start = toQN(n.start);
            c.end = toQN(n.end);
            c.idx = c.lyricIdx = -1;
            out.push_back(c);
        }
    }
    return out;
}

void NoteEditor::paste(std::span<const Note> clip, double at) {
    if (clip.empty()) {
        return;
    }
    double first = clip[0].start;
    for (const Note &n : clip) {
        first = std::min(first, n.start);
    }
    for (Note &n : notes) {
        n.sel = false;
    }
    const double dq = toQN(at) - first;
    for (Note n : clip) {
        n.start = fromQN(n.start + dq);
        n.end = fromQN(n.end + dq);
        n.sel = true;
        n.idx = n.lyricIdx = -1;
        notes.push_back(n);
    }
}

bool NoteEditor::duplicateSelected() {
    const std::vector<Note> clip = copySelected();
    if (clip.empty()) {
        return false;
    }
    double end = clip[0].end;
    for (const Note &n : clip) {
        end = std::max(end, n.end);
    }
    paste(clip, fromQN(end));
    return true;
}

bool NoteEditor::nudgeSelected(const std::function<double(double)> &move, int semitones) {
    // on a copy, so nothing changes if any note would go out of range
    std::vector<Note> out = notes;
    bool any = false;
    for (Note &n : out) {
        if (!n.sel) {
            continue;
        }
        n.start = move(n.start);
        n.end = move(n.end);
        n.pitch += semitones;
        any = true;
        if (n.pitch < 0 || n.pitch > 127 || n.start < 0 || !(n.end > n.start)) {
            return false;
        }
    }
    if (any) {
        notes = std::move(out);
    }
    return any;
}

bool NoteEditor::splitAt(double t, int note) {
    bool any = false;
    const size_t count = notes.size(); // not the halves added on the way
    for (size_t i = 0; i < count; i++) {
        const bool wanted = note >= 0 ? static_cast<int>(i) == note : notes[i].sel;
        if (!wanted || t < notes[i].start + minLen || t > notes[i].end - minLen) {
            continue;
        }
        // the lyric stays on the first half; velocity, channel and mute go to both
        Note second = notes[i];
        second.start = t;
        second.idx = second.lyricIdx = -1;
        second.lyric.clear();
        notes[i].end = t;
        notes.push_back(second);
        any = true;
    }
    return any;
}

bool NoteEditor::joinSelected() {
    std::vector<int> sel;
    for (size_t i = 0; i < notes.size(); i++) {
        if (notes[i].sel) {
            sel.push_back(static_cast<int>(i));
        }
    }
    if (sel.size() < 2) {
        return false;
    }

    // the selected notes of each voice, channel and pitch join on their own, by start; with no two
    // on one pitch, they all join into one note
    const auto pitchOf = [&](int i) {
        const Note &n = notes[idx(i)];
        return std::tie(n.voice, n.chan, n.pitch);
    };
    std::sort(sel.begin(), sel.end(), [&](int a, int b) {
        return std::tuple_cat(pitchOf(a), std::tie(notes[idx(a)].start)) <
               std::tuple_cat(pitchOf(b), std::tie(notes[idx(b)].start));
    });
    std::vector<std::vector<int>> groups;
    for (size_t k = 0; k < sel.size(); k++) {
        if (k == 0 || pitchOf(sel[k]) != pitchOf(sel[k - 1])) {
            groups.emplace_back();
        }
        groups.back().push_back(sel[k]);
    }
    if (std::ranges::none_of(groups, [](const auto &g) { return g.size() > 1; })) {
        std::sort(sel.begin(), sel.end(),
                  [&](int a, int b) { return notes[idx(a)].start < notes[idx(b)].start; });
        groups = {sel};
    }

    std::vector<int> drop;
    for (const std::vector<int> &g : groups) {
        Note &first = notes[idx(g[0])];
        // lyrics are joined, dropping the hyphens between syllables: "hel-" + "lo" -> "hello"
        for (size_t k = 1; k < g.size(); k++) {
            const Note &n = notes[idx(g[k])];
            first.end = std::max(first.end, n.end);
            drop.push_back(g[k]);
            if (n.lyric.empty()) {
                continue;
            }
            if (!first.lyric.empty() && first.lyric.back() == '-') {
                first.lyric.pop_back();
            }
            first.lyric += n.lyric;
        }
    }

    // remove the rest, highest index first so the others stay valid
    std::sort(drop.begin(), drop.end(), std::greater<int>());
    for (const int i : drop) {
        if (notes[idx(i)].idx >= 0) {
            deleted.push_back(notes[idx(i)].idx);
        }
        notes.erase(notes.begin() + i);
    }
    return !drop.empty();
}

std::optional<NoteEditor::Box> NoteEditor::marquee() const {
    if (mode != MARQUEE) {
        return std::nullopt;
    }
    return Box{
        std::min(downX, curX), std::min(downY, curY), std::max(downX, curX), std::max(downY, curY)
    };
}

std::vector<std::string> splitSyllables(const std::string &text) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : text) {
        if (isspace(static_cast<unsigned char>(ch))) {
            if (!cur.empty()) {
                out.push_back(cur);
                cur.clear();
            }
            continue;
        }
        cur += ch;
        // a lone "-" isn't a syllable: it's kept to start the next one
        if (ch == '-' && cur != "-") {
            out.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty() && cur != "-") {
        out.push_back(cur);
    }
    return out;
}
