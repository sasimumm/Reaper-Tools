#define REAPERAPI_IMPLEMENT
#include "analysis.h"
#include <cassert>
#include <thread>

void redraw() {}

int main() {
    static int audio;
    g_session.audio = reinterpret_cast<MediaItem *>(&audio);
    GetActiveTake = [](MediaItem *item) { return reinterpret_cast<MediaItem_Take *>(item); };
    GetResourcePath = [] { return ""; };
    CreateTakeAudioAccessor = [](MediaItem_Take *take) {
        return reinterpret_cast<AudioAccessor *>(take);
    };
    DestroyAudioAccessor = [](AudioAccessor *) {};
    AudioAccessorStateChanged = [](AudioAccessor *) { return true; };
    GetMediaItemTake_Source = [](MediaItem_Take *) -> PCM_source * { return nullptr; };
    GetMediaSourceNumChannels = [](PCM_source *) { return 1; };
    GetAudioAccessorSamples = [](AudioAccessor *, int, int, double, int, double *) { return 0; };

    g_session.audioLen = 0.25;
    requestAnalysis(false);
    while (analysisProgress() >= 0) {
        std::this_thread::yield();
        pollJob();
    }
    assert(g_analysis.spec->frames > 0 && g_analysis.error.empty());
    const int version = g_analysis.valVersion;

    // An accessor edit followed by a failed read must leave no old pitches or snap targets.
    g_analysis.estimated.push_back({1, 7, 60});
    g_analysis.snapTimes.push_back(0.1);
    CreateTakeAudioAccessor = [](MediaItem_Take *) -> AudioAccessor * { return nullptr; };
    requestAnalysis(false);
    assert(!g_analysis.error.empty() && g_analysis.valVersion > version);
    assert(g_analysis.spec->frames == 0 && g_analysis.estimated.empty() &&
           g_analysis.snapTimes.empty());

    g_analysis.snapTimes.push_back(0.1);
    g_session.audioLen = 901;
    requestAnalysis(false);
    assert(!g_analysis.error.empty() && g_analysis.snapTimes.empty());
}
