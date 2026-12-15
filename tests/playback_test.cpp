// Exercise playback against a project with an unrelated, similarly named effect.
#define REAPERAPI_IMPLEMENT
#include "analysis.h"
#include "notes/commands.h"
#include "playback/isolate.h"
#include "playback/preview.h"
#include "shared/guard.h"
#include <cassert>
#include <filesystem>

void ReportFailure(const char *, const char *) noexcept { assert(false); }
double frameTime(double t) { return t; }
int suggestionVoice(size_t) { return 0; }
bool covered(size_t) { return false; }
const std::vector<Segment> &suggestions() { return g_analysis.estimated; }

static int released;
class PreviewSource final : public PCM_source {
  public:
    ~PreviewSource() override { ++released; }
    PCM_source *Duplicate() override { return nullptr; }
    bool IsAvailable() override { return true; }
    const char *GetType() override { return "MIDI"; }
    bool SetFileName(const char *) override { return false; }
    int GetNumChannels() override { return 0; }
    double GetSampleRate() override { return 0; }
    double GetLength() override { return 1; }
    int PropertiesWindow(HWND) override { return 0; }
    void GetSamples(PCM_source_transfer_t *) override {}
    void GetPeakInfo(PCM_source_peaktransfer_t *) override {}
    void SaveState(ProjectStateContext *) override {}
    int LoadState(const char *, ProjectStateContext *) override { return 0; }
    void Peaks_Clear(bool) override {}
    int PeaksBuild_Begin() override { return 0; }
    int PeaksBuild_Run() override { return 0; }
    void PeaksBuild_Finish() override {}
};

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

    // Switch tabs before stopping. A failed stop must leave the registration alive for retry.
    std::filesystem::create_directories(PLAYBACK_TEST_DIR "/Data");
    g_session.midi = g_session.audio;
    g_settings.audition = true;
    static double now = 0;
    time_precise = [] { return now; };
    Master_GetPlayRate = [](ReaProject *) { return 1.; };
    PCM_Source_CreateFromFile = [](const char *) -> PCM_source * { return new PreviewSource; };
    static preview_register_t *active;
    PlayTrackPreview2Ex = [](ReaProject *owner, preview_register_t *reg, int, double) {
        assert(owner == reinterpret_cast<ReaProject *>(&project));
        active = reg;
        return 1;
    };
    static int stops = 0;
    StopTrackPreview2 = [](ReaProject *owner, preview_register_t *reg) {
        assert(owner == reinterpret_cast<ReaProject *>(&project) && reg == active);
        return ++stops == 1 ? 0 : 1;
    };
    previewPitch(60);
    EnumProjects = [](int, char *, int) { return reinterpret_cast<ReaProject *>(&track); };
    stopPreviews(false);
    assert(stops == 1 && released == 0);
    now = 5;
    stopPreviews(true);
    assert(stops == 2 && released == 1);
}
