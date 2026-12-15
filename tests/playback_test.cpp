// Exercise playback against a project with an unrelated, similarly named effect.
#define REAPERAPI_IMPLEMENT
#include "analysis.h"
#include "notes/commands.h"
#include "playback/isolate.h"
#include "shared/guard.h"
#include <cassert>
#include <filesystem>

void ReportFailure(const char *, const char *) noexcept { assert(false); }
double frameTime(double t) { return t; }
int suggestionVoice(size_t) { return 0; }
bool covered(size_t) { return false; }
const std::vector<Segment> &suggestions() { return g_analysis.estimated; }

int main() {
    static int track, project, audio;
    g_session.audio = reinterpret_cast<MediaItem *>(&audio);
    ValidatePtr2 = [](ReaProject *, void *, const char *) { return true; };
    GetMediaItem_Track = [](MediaItem *) { return reinterpret_cast<MediaTrack *>(&track); };
    EnumProjects = [](int, char *, int) { return reinterpret_cast<ReaProject *>(&project); };
    GetResourcePath = [] { return PLAYBACK_TEST_DIR; };
    RecursiveCreateDirectory = [](const char *path, size_t) {
        std::filesystem::create_directories(path);
        return 1;
    };
    GetPlayState = [] { return 0; };
    GetCursorPosition = [] { return 0.; };
    static int effects = 1, writes = 0;
    TrackFX_GetCount = [](MediaTrack *) { return effects; };
    TrackFX_GetFXName = [](MediaTrack *, int, char *, int) {
        assert(false && "display names cannot establish ownership");
        return false;
    };
    TrackFX_AddByName = [](MediaTrack *, const char *, bool, int mode) {
        assert(mode < 0);
        return effects++;
    };
    static GUID eq, filter;
    TrackFX_GetFXGUID = [](MediaTrack *, int fx) { return fx ? &filter : &eq; };
    guidToString = [](const GUID *g, char *buf) { *buf = g == &filter ? 'F' : 'E'; };
    TrackFX_Delete = [](MediaTrack *, int fx) {
        assert(fx == 1);
        --effects;
        return true;
    };
    TrackFX_SetParam = [](MediaTrack *, int fx, int, double) {
        assert(fx == 1);
        ++writes;
        return true;
    };
    updateIsolate();
    setIsolate(false);
    assert(effects == 1 && writes == 0);
    setIsolate(true);
    assert(isolateOn() && effects == 2 && writes > 0);
    setIsolate(false);
    assert(!isolateOn() && effects == 1);
}
