// Simulate host failures that the in-memory Take in notesync_test cannot exercise.
#define REAPERAPI_IMPLEMENT
#include "notes/takesync.h"
#include "shared/guard.h"
#include <cassert>

static int source = 1, destination = 0;
static bool available = false;
static int *lead = &source;
static int lookups;
static int &count(MediaItem_Take *take) { return *reinterpret_cast<int *>(take); }

MediaItem *VoiceItem(MediaItem *, int voice, bool) {
    ++lookups;
    if (voice == 0) {
        return reinterpret_cast<MediaItem *>(lead);
    }
    return voice == 1 && available ? reinterpret_cast<MediaItem *>(&destination) : nullptr;
}
void redraw() {}
void ReportFailure(const char *, const char *) noexcept {}

int main() {
    static int undo = 0;
    Undo_BeginBlock2 = [](ReaProject *) { ++undo; };
    Undo_EndBlock2 = [](ReaProject *, const char *, int) { --undo; };
    UpdateArrange = [] {};
    ValidatePtr2 = [](ReaProject *, void *, const char *) { return true; };
    TakeIsMIDI = [](MediaItem_Take *) { return true; };
    GetActiveTake = [](MediaItem *item) { return reinterpret_cast<MediaItem_Take *>(item); };
    GetMediaItemTake_Item = [](MediaItem_Take *take) {
        return reinterpret_cast<MediaItem *>(take);
    };
    static bool itemMuted = false, noteMuted = false;
    GetMediaItemInfo_Value = [](MediaItem *, const char *key) {
        if (std::string_view(key) == "B_MUTE") {
            return itemMuted ? 1. : 0.;
        }
        return std::string_view(key) == "D_LENGTH" ? 10. : 0.;
    };
    GetMediaItemTakeInfo_Value = [](MediaItem_Take *, const char *) { return 0.; };
    TimeMap2_QNToTime = [](ReaProject *, double t) { return t; };
    CountTempoTimeSigMarkers = [](ReaProject *) { return 0; };
    MIDI_GetHash = [](MediaItem_Take *t, bool, char *p, int) {
        *p = static_cast<char>('0' + count(t));
        return true;
    };
    static bool rejectBackup = false;
    MIDI_GetAllEvts = [](MediaItem_Take *t, char *buf, int *size) {
        if (rejectBackup) {
            return false;
        }
        *size = 1;
        *buf = static_cast<char>(count(t));
        return true;
    };
    MIDI_SetAllEvts = [](MediaItem_Take *t, const char *buf, int size) {
        assert(size == 1);
        count(t) = static_cast<unsigned char>(*buf);
        return true;
    };
    static bool lyric = false;
    MIDI_CountEvts = [](MediaItem_Take *t, int *notes, int *, int *texts) {
        if (notes) {
            *notes = count(t);
        }
        if (texts) {
            *texts = lyric ? 1 : 0;
        }
        return 1;
    };
    MIDI_GetNote = [](MediaItem_Take *, int, bool *sel, bool *muted, double *, double *end, int *,
                      int *pitch, int *) {
        *sel = true;
        *muted = noteMuted;
        *end = 1;
        *pitch = 60;
        return true;
    };
    MIDI_GetProjTimeFromPPQPos =
        MIDI_GetPPQPosFromProjTime = [](MediaItem_Take *, double p) { return p; };
    static bool rejectDelete = false, rejectInsert = true;
    MIDI_DeleteNote = [](MediaItem_Take *t, int) {
        if (rejectDelete) {
            return false;
        }
        --count(t);
        return true;
    };
    MIDI_InsertNote = [](MediaItem_Take *t, bool, bool, double, double, int, int, int,
                         const bool *) {
        if (rejectInsert) {
            return false;
        }
        ++count(t);
        return true;
    };
    MIDI_Sort = [](MediaItem_Take *) {};
    loadNotes();
    // Moving the audio can change its lead even while the original take stays valid.
    assert(g_session.ed.deleteSelected());
    lead = &destination;
    assert(notesStale() && !commitNotes());
    assert(source == 1 && g_session.ed.notes.empty() &&
           g_session.midi == VoiceItem(nullptr, 0, false));
    lead = &source;
    loadNotes();
    assert(!commitNotes(1)); // unavailable destination
    assert(source == 1 && destination == 0 && undo == 0);
    g_session.ed.notes.front().pitch++;
    assert(!commitNotes()); // deleted but could not reinsert
    assert(source == 1 && g_session.ed.notes.front().pitch == 60 && undo == 0);

    available = true;
    rejectInsert = false;
    rejectDelete = true;
    assert(!commitNotes(1)); // destination written, source deletion rejected
    assert(source == 1 && destination == 0 && undo == 0);
    rejectDelete = false;
    rejectBackup = true;
    assert(!commitNotes(1));
    assert(source == 1 && destination == 0 && undo == 0);
    rejectBackup = false;
    assert(commitNotes(1));
    assert(source == 0 && destination == 1 && undo == 0);

    // Rewriting lyrics after adding a note must preserve the complete event.
    static int rewritten = 0;
    lyric = true;
    MIDI_GetTextSysexEvt = [](MediaItem_Take *, int, bool *, bool *, double *, int *type, char *buf,
                              int *size) {
        *type = LYRIC_EVENT;
        std::fill_n(buf, std::min(*size, 1400), 'x');
        *size = 1400;
        return true;
    };
    MIDI_DeleteTextSysexEvt = [](MediaItem_Take *, int) { return true; };
    MIDI_InsertTextSysexEvt = [](MediaItem_Take *, bool, bool, double, int, const char *,
                                 int size) {
        rewritten = size;
        return true;
    };
    g_session.voice = 1;
    loadNotes();
    g_session.ed.notes.push_back({2, 3, 64});
    assert(commitNotes());
    assert(rewritten == 1400);

    // Muting the reference item or one of its notes removes its suggestions.
    static int reference = 1;
    CountTracks = [](ReaProject *) { return 1; };
    GetTrack = [](ReaProject *, int) { return reinterpret_cast<MediaTrack *>(&reference); };
    GetTrackGUID = [](MediaTrack *) -> GUID * { return nullptr; };
    guidToString = [](const GUID *, char *buf) { *buf = 'G'; };
    CountTrackMediaItems = [](MediaTrack *) { return 1; };
    GetTrackMediaItem = [](MediaTrack *tr, int) { return reinterpret_cast<MediaItem *>(tr); };
    lyric = false;
    g_session.audioLen = 10;
    g_settings.reference = "G";
    g_settings.suggestFrom = FROM_REFERENCE;
    loadReference();
    assert(g_session.reference.size() == 1);
    noteMuted = true;
    loadReference();
    assert(g_session.reference.empty());
    noteMuted = false;
    itemMuted = true;
    loadReference();
    assert(g_session.reference.empty());
    itemMuted = false;
    loadReference();
    assert(g_session.reference.size() == 1);

    // Every visible track checks eligibility. Scan the voices once per project change.
    static int change = 0;
    GetProjectStateChangeCount = [](ReaProject *) { return change; };
    GetMediaItem_Track = [](MediaItem *item) { return reinterpret_cast<MediaTrack *>(item); };
    auto *track = GetTrack(nullptr, 0);
    lookups = 0;
    assert(canReference(track) && canReference(track) && voiceTracks().size() == 2);
    assert(lookups == WINDOW_VOICES);
    lead = &reference;
    ++change;
    assert(!canReference(track) && lookups == 2 * WINDOW_VOICES);
}
