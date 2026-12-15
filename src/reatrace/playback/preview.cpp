// Auditioning notes: short MIDI previews played through the notes track.
#include "playback/preview.h"

#include "index.h"
#include <cstdio>
#include <span>
#include <string>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

// --- note preview ----------------------------------------------------------------------

// Plays a short note through the notes track (so through its synth) as a track preview, from a
// tiny generated MIDI file per pitch; nothing needs to be armed. Previews always play to the end:
// stopping one mid-note leaves the synth without a note-off, so a pool lets them overlap.

// Seconds (at normal speed) before a finished preview is stopped. The file is ~1 s at 120 bpm;
// generous in case REAPER plays it at a slower project tempo, since stopping before the
// note-off hangs the note.
static const double PREVIEW_LIFE = 2.5;
static const int PREVIEW_SLOTS = 16; // previews that can overlap

// One slot of the pool.
struct Preview {
    preview_register_t reg; // owns reg.src while set
    bool init;              // reg.mutex is initialised (once, then reused)
    ReaProject *project;    // owns the active registration until stop succeeds or the tab closes
    double started;         // time_precise() when it started
};
static Preview g_previews[PREVIEW_SLOTS];

// Stops a preview (if playing) and frees its source.
static void stopPreview(Preview &p) {
    if (p.project && ValidatePtr2(NULL, p.project, "ReaProject*") &&
        !StopTrackPreview2(p.project, &p.reg)) {
        return; // still registered: keep the slot and retry on the timer
    }
    p.project = NULL;
    delete p.reg.src;
    p.reg.src = NULL;
}

// Stops every preview, or only those that have had time to finish.
void stopPreviews(bool onlyFinished) {
    const double now = time_precise();
    for (Preview &p : g_previews) {
        if (!p.project) {
            continue;
        }
        if (!onlyFinished || !ValidatePtr2(NULL, p.project, "ReaProject*") ||
            now - p.started > PREVIEW_LIFE / std::max(0.1, Master_GetPlayRate(p.project))) {
            stopPreview(p);
        }
    }
}

// Writes bytes to path, replacing it; on macOS and Linux never through a symlink.
static bool writeFile(const std::string &path, std::span<const unsigned char> bytes) {
#ifdef _WIN32
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) {
        return false;
    }
#pragma clang unsafe_buffer_usage begin
    const bool ok = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
#pragma clang unsafe_buffer_usage end
    return fclose(f) == 0 && ok;
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return false;
    }
    const bool ok = write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size());
    return close(fd) == 0 && ok;
#endif
}

// Plays a note of this pitch through the notes track, if auditioning is on and a slot is free.
void previewPitch(int pitch) {
    if (!g_settings.audition || pitch < 0 || pitch > 127 || !g_session.midi ||
        !ValidatePtr2(NULL, g_session.midi, "MediaItem*")) {
        return;
    }

    ReaProject *project = EnumProjects(-1, NULL, 0);
    if (!project) {
        return;
    }
    stopPreviews(true);
    Preview *slot = NULL;
    for (Preview &p : g_previews) {
        if (!p.project) {
            slot = &p;
            break;
        }
    }
    if (!slot) {
        return; // all busy: skip rather than cut a note off
    }

    // Written fresh every time into REAPER's per-user resource folder, never following a symlink.
    // One file per pitch, in case REAPER caches MIDI file sources by path; files of playing
    // previews are only rewritten with identical bytes.
    // At most 2047 characters, as the fixed buffer this was formatted into allowed.
    const std::string path = (std::string(GetResourcePath()) + "/Data/reatrace-preview-" +
                              std::to_string(pitch) + ".mid")
                                 .substr(0, 2047);

    // format 0, 96 ticks per quarter: note on; note off after 77 ticks (~0.4 s at 120 bpm); end
    // of track 106 ticks later, so the note-off isn't on the source's last tick (where it was not
    // played, leaving the note hanging). No "all notes off": it would also stop the track's other
    // sounding notes, playback's and overlapping previews' on the same channel.
    // clang-format off: the two chunk headers, then one MIDI event per line
    const unsigned char smf[] = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
                                 'M', 'T', 'r', 'k', 0, 0, 0, 12,
                                 0, 0x90, static_cast<unsigned char>(pitch), 96,
                                 77, 0x80, static_cast<unsigned char>(pitch), 0,
                                 106, 0xff, 0x2f, 0};
    // clang-format on
    if (!writeFile(path, smf)) {
        return;
    }

    if (!slot->init) {
#ifdef _WIN32
        InitializeCriticalSection(&slot->reg.cs);
#else
        pthread_mutex_init(&slot->reg.mutex, NULL);
#endif
        slot->init = true;
    }
    slot->reg.src = PCM_Source_CreateFromFile(path.c_str());
    if (!slot->reg.src) {
        return;
    }
    slot->reg.m_out_chan = -1; // -1: play through preview_track
    slot->reg.preview_track = GetMediaItem_Track(g_session.midi);
    slot->reg.curpos = 0;
    slot->reg.loop = false;
    slot->reg.volume = 1;
    if (PlayTrackPreview2Ex(project, &slot->reg, 0, 0)) {
        slot->project = project;
        slot->started = time_precise();
    } else {
        stopPreview(*slot);
    }
}

static int g_lastDragPitch = -1; // pitch of the dragged note last heard, -1 if none

void previewDragStarted(int pitch) { g_lastDragPitch = pitch; }

// While drawing or moving, play the dragged note again whenever its pitch changes.
void previewDragged() {
    const int dragged = g_session.ed.dragNote();
    const int pitch = dragged >= 0 ? g_session.ed.notes[idx(dragged)].pitch : -1;
    if (pitch >= 0 && pitch != g_lastDragPitch) {
        previewPitch(pitch);
    }
    g_lastDragPitch = pitch;
}
