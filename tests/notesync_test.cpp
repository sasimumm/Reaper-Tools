// Self-check for notes <-> MIDI take: run `build/notesync_test`.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "notes/notesync.h"

// A take like REAPER's: indices stay put until sort(), inserted events are appended, sort() orders
// notes by start then pitch and text events by position. 960 PPQ per second. Notes are kept on
// whole ticks, truncated: what REAPER does with a fractional position need not be our rounding.
// Deleting from a take with unsorted changes fails the check, as REAPER can then delete the wrong
// note-off. Notes are only selected in place, never moved: that could pair them with another's
// note-off.
class FakeTake : public Take {
  public:
    std::vector<NoteEvent> notes; // in PPQ
    std::vector<TextEvent> texts;
    int sorts = 0;         // how many times sort() was called
    bool unsorted = false; // notes set or inserted since the last sort()
    double position = 0;   // where the item starts: moving it changes every note's project time

    const void *identity() override { return this; }

    // Every event, in order, as text: changes whenever any event does.
    std::string hash() override {
        std::string h;
        char buf[96];
        for (const NoteEvent &n : notes) {
            snprintf(buf, sizeof(buf), "n%g,%g,%d,%d;", n.start, n.end, n.pitch, n.sel ? 1 : 0);
            h += buf;
        }
        for (const TextEvent &t : texts) {
            snprintf(buf, sizeof(buf), "t%g,%d,", t.ppq, t.type);
            h += buf + t.text + ";";
        }
        return h;
    }

    std::string timeMapping() override { return std::to_string(position); }
    double toTime(double ppq) override { return position + ppq / 960; }
    double toPPQ(double time) override { return (time - position) * 960; }
    int noteCount() override { return static_cast<int>(notes.size()); }
    NoteEvent note(int i) override { return notes[static_cast<size_t>(i)]; }
    int textCount() override { return static_cast<int>(texts.size()); }

    bool text(int i, TextEvent *out) override {
        *out = texts[static_cast<size_t>(i)];
        return true;
    }

    void selectNote(int i, bool sel) override { notes[static_cast<size_t>(i)].sel = sel; }
    void deleteNote(int i) override {
        assert(!unsorted);
        notes.erase(notes.begin() + i);
    }
    void insertNote(const NoteEvent &n) override {
        notes.push_back(ticks(n));
        unsorted = true;
    }
    static NoteEvent ticks(NoteEvent n) {
        n.start = floor(n.start);
        n.end = floor(n.end);
        return n;
    }
    void deleteText(int i) override {
        assert(!unsorted);
        texts.erase(texts.begin() + i);
    }
    void insertText(const TextEvent &t) override { texts.push_back(t); }

    void sort() override {
        sorts++;
        unsorted = false;
        std::stable_sort(notes.begin(), notes.end(), [](const NoteEvent &a, const NoteEvent &b) {
            return a.start < b.start || (a.start == b.start && a.pitch < b.pitch);
        });
        std::stable_sort(texts.begin(), texts.end(),
                         [](const TextEvent &a, const TextEvent &b) { return a.ppq < b.ppq; });
    }
};

static const int TRACK_NAME = 3; // another text event type, which must be left alone

// Loads, edits with `edit`, writes, reads back.
template <class F> static std::vector<Note> roundTrip(FakeTake &t, NoteChanges *changes, F edit) {
    const TakeSnapshot snap = snapshotOf(t);
    const std::vector<Note> loaded = readNotes(t);
    std::vector<Note> edited = loaded;
    std::vector<int> deleted;
    edit(edited, deleted);
    *changes = diffNotes(loaded, edited, deleted);
    assert(writeNotes(t, snap, loaded, edited, deleted, 96));
    return readNotes(t);
}

// Three notes, a second apart, two with lyrics; an orphan lyric and a track name.
static FakeTake song() {
    FakeTake t;
    t.notes = {{0, 480, 60, false, 96}, {960, 1440, 62, false, 96}, {1920, 2400, 64, false, 96}};
    t.texts = {
        {0, TRACK_NAME, "Lead"},
        {0, LYRIC_EVENT, "hel-"},
        {960, LYRIC_EVENT, "lo"},
        {3000, LYRIC_EVENT, "orphan"}
    };
    return t;
}

// The take's lyric events' texts, in order.
static std::vector<std::string> lyricTexts(const FakeTake &t) {
    std::vector<std::string> out;
    for (const Take::TextEvent &e : t.texts) {
        if (e.type == LYRIC_EVENT) {
            out.push_back(e.text);
        }
    }
    return out;
}

int main() {
    NoteChanges c;

    // reading: times converted, lyrics on the notes starting there; other text events ignored
    {
        FakeTake t = song();
        const std::vector<Note> n = readNotes(t);
        assert(n.size() == 3 && n[0].start == 0 && n[1].start == 1 && n[1].end == 1.5);
        assert(n[0].lyric == "hel-" && n[0].lyricIdx == 1 && n[1].lyric == "lo" &&
               n[2].lyric.empty());
        assert(n[0].idx == 0 && n[2].idx == 2);
    }

    // a chord: the lyric goes on the first note starting there, not both
    {
        FakeTake t;
        t.notes = {{0, 480, 60, false, 96}, {0, 480, 67, false, 96}};
        t.texts = {{0.2, LYRIC_EVENT, "ah"}}; // within half a tick
        const std::vector<Note> n = readNotes(t);
        assert(n[0].lyric == "ah" && n[1].lyric.empty());
    }

    // transposing one of two notes starting together past the other keeps each note's lyric, also
    // when only the upper one has a lyric, and when a new lower note joins them
    {
        FakeTake t;
        t.notes = {{0, 480, 60, false, 96}, {0, 480, 64, false, 96}};
        t.texts = {{0, LYRIC_EVENT, "lo"}, {0, LYRIC_EVENT, "hi"}};
        std::vector<Note> n =
            roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) { e[0].pitch = 67; });
        assert(n[0].pitch == 64 && n[0].lyric == "hi" && n[1].pitch == 67 && n[1].lyric == "lo");

        t.texts = {{0, LYRIC_EVENT, "up"}};
        t.notes = {{0, 480, 60, false, 96}, {0, 480, 64, false, 96}};
        n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) { e[0].pitch = 67; });
        assert(n[0].pitch == 64 && n[0].lyric.empty() && n[1].pitch == 67 && n[1].lyric == "up");
        n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            e.push_back({0, 0.5, 50, false, -1});
        });
        assert(n[0].pitch == 50 && n[0].lyric.empty() && n[2].pitch == 67 && n[2].lyric == "up");
        n = roundTrip(t, &c, [](std::vector<Note> &, std::vector<int> &) {});
        assert(!c.data && n[2].lyric == "up"); // placeholders read back as no lyric
    }

    // nothing changed: nothing written but the sort, no undo point
    {
        FakeTake t = song();
        const FakeTake before = t;
        roundTrip(t, &c, [](std::vector<Note> &, std::vector<int> &) {});
        assert(!c.data && !c.lyrics && t.notes.size() == before.notes.size() &&
               t.texts.size() == before.texts.size());
    }

    // selection only: written to the take, but no undo point and lyrics untouched
    {
        FakeTake t = song();
        const std::vector<Note> n =
            roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) { e[2].sel = true; });
        assert(!c.data && !c.lyrics && n[2].sel && t.texts.size() == 4);
    }

    // overlapping notes of one pitch and channel: the earlier ends where the later starts
    {
        std::vector<Note> n = {{1, 3, 60, false, 0},   {2, 4, 60, false, 1},
                               {1.5, 5, 62, false, 2}, {2.5, 2.7, 60, false, 3},
                               {1, 2, 64, false, 4},   {1, 3, 64, false, 5}};
        n[3].chan = 1;     // another channel: left alone
        n[5].lyric = "la"; // on the dropped twin: the kept one takes it
        n[5].lyricMuted = true;
        std::vector<int> del;
        assert(trimOverlaps(n, del, {}));
        assert(n.size() == 5 && n[0].end == 2 && n[1].end == 4 && n[2].end == 5 && n[3].end == 2.7);
        // starting together: one note, the longer, keeping the lyric; the other deleted
        assert(n[4].end == 3 && n[4].lyric == "la" && n[4].lyricMuted && n[4].idx == 4 &&
               del == std::vector<int>{5});
        assert(!trimOverlaps(n, del, {}));
    }

    // overlaps already in the take are left, unless an edited note collides with them
    {
        const std::vector<Note> loaded = {
            {0, 2, 60, false, 0}, {1, 3, 60, false, 1}, {0, 1, 62, false, 2}, {0, 2, 62, false, 3}
        };
        std::vector<Note> n = loaded;
        std::vector<int> del;
        n[0].sel = true;
        assert(!trimOverlaps(n, del, loaded) && n.size() == 4 && n[0].end == 2 && del.empty());
        n[1].start = 1.5; // moved: the note it overlaps is cut there
        assert(trimOverlaps(n, del, loaded) && n[0].end == 1.5 && n[2].end == 1 && n[3].end == 2);
    }

    // and through a write: selecting a note keeps the take's overlap
    {
        FakeTake t;
        t.notes = {{0, 1920, 60, false, 96}, {960, 1440, 60, false, 96}};
        const TakeSnapshot snap = snapshotOf(t);
        const std::vector<Note> loaded = readNotes(t);
        std::vector<Note> edited = loaded;
        std::vector<int> del;
        edited[0].sel = true;
        assert(!trimOverlaps(edited, del, loaded));
        assert(writeNotes(t, snap, loaded, edited, del, 96));
        assert(t.notes[0].end == 1920 && t.notes[0].sel && t.notes[1].end == 1440);
    }

    // a twin doesn't hide an overlap from the note before it
    {
        std::vector<Note> n = {{0, 10, 60, false, 0}, {0, 4, 60, false, 1}, {5, 8, 60, false, 2}};
        std::vector<int> del;
        assert(trimOverlaps(n, del, {}) && n.size() == 2 && n[0].end == 5 &&
               del == std::vector<int>{1});
    }

    // notes moved off whole ticks (a paste at the cursor, a resize onto an onset, quantising)
    // keep their lyrics, though the take truncates their starts
    {
        FakeTake t = song();
        const std::vector<Note> n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            e[0].start += 0.7 / 960; // 0.7 of a tick: rounds up, truncates down
            e[1].start += 1.6 / 960;
            e[1].end += 1.6 / 960;
        });
        assert(n.size() == 3 && n[0].lyric == "hel-" && n[1].lyric == "lo");
    }

    // copies of notes with lyrics (a clone drag) keep the lyrics, also landing on other notes
    for (const double shift : {4.0, 1.0, 0.5}) {
        FakeTake t = song();
        const std::vector<Note> n = roundTrip(t, &c, [&](std::vector<Note> &e, std::vector<int> &) {
            for (size_t i = 0; i < 2; i++) {
                Note copy = e[i];
                copy.start += shift;
                copy.end += shift;
                copy.idx = copy.lyricIdx = -1;
                e.push_back(copy);
            }
        });
        int hel = 0, lo = 0;
        for (const Note &x : n) {
            hel += x.lyric == "hel-";
            lo += x.lyric == "lo";
        }
        assert(n.size() == 5 && hel == 2 && lo == 2);
    }

    // moving a note with a lyric moves its lyric; the orphan lyric and the track name stay
    {
        FakeTake t = song();
        const std::vector<Note> n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            e[1].start = 2.5;
            e[1].end = 3;
        });
        assert(c.data && c.lyrics);
        assert(n.size() == 3 && n[2].pitch == 62 && n[2].start == 2.5 && n[2].lyric == "lo");
        assert(n[1].pitch == 64 && n[1].lyric.empty());
        const std::vector<std::string> l = lyricTexts(t);
        assert(std::count(l.begin(), l.end(), "orphan") == 1 &&
               std::count(l.begin(), l.end(), "lo") == 1);
        assert(t.texts[0].type == TRACK_NAME);
    }

    // deleting several notes removes the right ones (highest index first) and their lyrics
    {
        FakeTake t = song();
        const std::vector<Note> n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &d) {
            d = {0, 2};
            e = {e[1]};
        });
        assert(c.data && c.lyrics && n.size() == 1 && n[0].pitch == 62 && n[0].lyric == "lo");
        const std::vector<std::string> l = lyricTexts(t);
        assert(l.size() == 2 && std::count(l.begin(), l.end(), "hel-") == 0);
    }

    // new notes are inserted with the velocity and their lyric; renaming a lyric rewrites it
    {
        FakeTake t = song();
        const std::vector<Note> n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            e.push_back({4, 4.5, 67, true, -1, "world"});
            e[0].lyric = "hey";
        });
        assert(c.data && c.lyrics && n.size() == 4 && n[3].pitch == 67 && n[3].sel &&
               n[3].lyric == "world");
        assert(n[0].lyric == "hey" && t.notes[3].vel == 96);
        assert(lyricTexts(t).size() == 4); // hey, lo, orphan, world
    }

    // a note's velocity, channel and mute are read, and kept by notes made from it (a split half)
    {
        FakeTake t = song();
        t.notes[0].vel = 25;
        t.notes[0].chan = 3;
        t.notes[0].muted = true;
        const std::vector<Note> n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            Note half = e[0];
            half.start = 0.25;
            half.idx = half.lyricIdx = -1;
            half.lyric.clear();
            e[0].end = 0.25;
            e.push_back(half);
        });
        assert(n.size() == 4 && n[1].start == 0.25 && n[1].vel == 25 && n[1].chan == 3 &&
               n[1].muted && n[0].vel == 25);
    }

    // a resized note is reinserted, so the lyrics are rewritten to stay with their notes
    {
        FakeTake t = song();
        const std::vector<Note> n =
            roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) { e[0].end = 0.75; });
        assert(c.data && c.lyrics && t.notes[0].end == 720);
        assert(n[0].lyric == "hel-" && n[1].lyric == "lo");
    }

    // the take changing after the notes were loaded makes writing them back refuse, leaving the
    // take as it is: the loaded notes refer to its events by index and keep times in project
    // seconds
    {
        // writing refused, and the take untouched
        auto refused = [](FakeTake &t, const TakeSnapshot &snap, std::span<const Note> loaded,
                          std::span<const Note> edited, const std::vector<int> &deleted = {}) {
            const std::string before = t.hash();
            const bool wrote = writeNotes(t, snap, loaded, edited, deleted, 96);
            return !wrote && t.hash() == before;
        };

        // the item moved (or the tempo changed): selecting a note must not write its old times
        // back
        FakeTake t = song();
        TakeSnapshot snap = snapshotOf(t);
        std::vector<Note> loaded = readNotes(t), edited = loaded;
        t.position = 2;
        assert(snapshotOf(t) != snap);
        edited[0].sel = true;
        assert(refused(t, snap, loaded, edited));
        assert(readNotes(t)[0].start == 2); // reloading gives the moved times

        // an action inserted a note during a drag: index 1 is now a different note
        t = song();
        snap = snapshotOf(t);
        loaded = readNotes(t);
        edited = loaded;
        t.insertNote({480, 700, 70, false});
        t.sort();
        edited[1].pitch = 63;
        assert(refused(t, snap, loaded, edited));

        // another take altogether (same events)
        FakeTake other = song();
        assert(refused(other, snapshotOf(t), readNotes(other), readNotes(other)));

        // unchanged: written
        t = song();
        snap = snapshotOf(t);
        loaded = readNotes(t);
        edited = loaded;
        edited[0].pitch = 61;
        assert(writeNotes(t, snap, loaded, edited, {}, 96) && readNotes(t)[0].pitch == 61);
    }

    // another voice's accepted notes are appended unselected, then sorted
    {
        FakeTake t = song();
        appendNotes(t, std::vector<Note>{{0.5, 0.75, 70, true, -1}}, 80);
        assert(t.notes.size() == 4 && t.notes[1].pitch == 70 && !t.notes[1].sel &&
               t.notes[1].vel == 80);
    }

    // and trimmed against the take's notes of their pitch
    {
        FakeTake t = song();
        const Note first = readNotes(t)[0];
        appendNotes(t,
                    std::vector<Note>{
                        {(first.start + first.end) / 2, first.end + 1, first.pitch, false, -1}
                    },
                    80);
        const std::vector<Note> n = readNotes(t);
        assert(n.size() == 4 && n[0].end < n[1].start + 1e-9 && n[1].pitch == first.pitch);
    }

    // moving several notes of one pitch past each other reinserts them rather than setting them
    {
        FakeTake t;
        t.notes = {
            {0, 480, 60, false, 70}, {960, 1440, 60, false, 80}, {1920, 2400, 60, false, 90}
        };
        t.notes[1].chan = 0;
        const std::vector<Note> n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            for (Note &x : e) {
                x.start += 1.5;
                x.end += 1.5;
            }
        });
        assert(n.size() == 3 && n[0].vel == 70 && n[1].vel == 80 && n[2].vel == 90);
        assert(t.notes[0].start == 1440 && t.notes[2].end == 3840);
    }

    // a lyric stays on its note's channel, with another channel's note of the pitch starting too
    {
        FakeTake t;
        t.notes = {{0, 480, 60, false, 96}, {0, 480, 60, false, 96}};
        t.notes[1].chan = 1;
        const std::vector<Note> n =
            roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) { e[1].lyric = "la"; });
        assert(n.size() == 2 && n[0].chan == 0 && n[0].lyric.empty() && n[1].chan == 1 &&
               n[1].lyric == "la");
    }

    // a note never ends before it starts
    {
        FakeTake t;
        const std::vector<Note> n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            e.push_back({1, 0.5, 60, false, -1});
        });
        assert(n.size() == 1 && t.notes[0].end > t.notes[0].start);
    }

    // a duplicate extended by its merge cuts the notes it now reaches
    {
        FakeTake t;
        t.notes = {{0, 960, 60, false, 96}, {1920, 2880, 60, false, 96}};
        roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            e.push_back({0, 4, 60, false, -1});
        });
        assert(t.notes.size() == 2 && t.notes[0].start == 0 && t.notes[0].end == 1920 &&
               t.notes[1].start == 1920 && t.notes[1].end == 2880);
    }

    // starts less than a tick apart are one start: the notes merge rather than overlap there
    {
        FakeTake t;
        roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            e.push_back({0, 0.0005, 60, false, -1});
            e.push_back({0.0004, 2, 60, false, -1});
        });
        assert(t.notes.size() == 1 && t.notes[0].start == 0 && t.notes[0].end == 1920);
    }

    // selecting a note leaves its timing, even a zero-length one's
    {
        FakeTake t;
        t.notes = {{480, 480, 60, false, 96}};
        roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) { e[0].sel = true; });
        assert(!c.data && t.notes[0].sel && t.notes[0].start == 480 && t.notes[0].end == 480);
    }

    // a lyric event's own selection and mute survive the lyrics being rewritten
    {
        FakeTake t = song();
        t.texts[2].muted = true; // "lo"
        t.texts[2].sel = true;
        const std::vector<Note> n = roundTrip(t, &c, [](std::vector<Note> &e, std::vector<int> &) {
            e[2].start += 0.25; // another note moved: the lyrics are rewritten
            e[2].end += 0.25;
        });
        assert(c.lyrics && n[1].lyric == "lo" && n[1].lyricMuted && n[1].lyricSel);
        assert(!n[0].lyricMuted && !n[0].lyricSel);
    }

    printf("ok\n");
}
