// Self-check for the isolate JSFX (PLAY-9): run `build/isolate_test`. Compiles the JSFX's sections
// with EEL2 (as REAPER does) and runs them on test tones the way REAPER calls them.
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "eel2/ns-eel-int.h" // NSEEL_PProc_THIS
#include "eel2/ns-eel.h"
#include "index.h"
#include "playback/isolate.h"

// EEL2 asks its host for a lock around its global tables; single-threaded here
extern "C" void NSEEL_HOSTSTUB_EnterMutex() {}
extern "C" void NSEEL_HOSTSTUB_LeaveMutex() {}

static const double SR = 48000; // sample rate, Hz
static const int BLOCK = 512;   // samples per @block call

// The isolate JSFX compiled into an EEL2 VM, with the variables REAPER would set.
struct Fx {
    NSEEL_VMCTX vm = NSEEL_VM_alloc();
    std::vector<EEL_F *> sliders;                        // slider1.. as sliders[0]..
    EEL_F *spl0, *spl1, *srate, *samplesblock, *playPos; // owned by vm
    NSEEL_CODEHANDLE init = nullptr, slider = nullptr, block = nullptr, sample = nullptr;

    // The JSFX's slider(i) function: slider i's value, 0 past the last.
    static EEL_F NSEEL_CGEN_CALL sliderByIndex(void *self, EEL_F *i) {
        const std::vector<EEL_F *> &s = static_cast<Fx *>(self)->sliders;
        const int k = static_cast<int>(*i) - 1;
        return k >= 0 && k < static_cast<int>(s.size()) ? *s[idx(k)] : 0;
    }

    // Registers REAPER's variables, reads the sliders' defaults and compiles the sections, then
    // runs @init.
    Fx() {
        NSEEL_VM_SetCustomFuncThis(vm, this);
        spl0 = NSEEL_VM_regvar(vm, "spl0");
        spl1 = NSEEL_VM_regvar(vm, "spl1");
        srate = NSEEL_VM_regvar(vm, "srate");
        samplesblock = NSEEL_VM_regvar(vm, "samplesblock");
        playPos = NSEEL_VM_regvar(vm, "play_position");
        *srate = SR;
        *samplesblock = BLOCK;

        const std::string src = isolateJSFX();
        // the header: "sliderN:default<...", then "@section" lines start the code sections
        std::array<std::string, 4> sections;
        int cur = -1;
        for (size_t p = 0; p < src.size();) {
            const size_t e = src.find('\n', p);
            const std::string l = src.substr(p, e - p);
            p = e == std::string::npos ? src.size() : e + 1;

            // in the header, "sliderN:default..." declares slider N
            if (l.rfind("slider", 0) == 0 && l.find(':') != std::string::npos && cur < 0) {
                const int n = std::stoi(l.substr(6));
                const std::string name = "slider" + std::to_string(n);
                EEL_F *v = NSEEL_VM_regvar(vm, name.c_str());
                *v = std::stod(l.substr(l.find(':') + 1));
                sliders.resize(std::max(sliders.size(), idx(n)));
                sliders[idx(n) - 1] = v;
            }

            static const std::array<const char *, 4> NAMES = {
                "@init", "@slider", "@block", "@sample"
            };
            bool header = false;
            for (int s = 0; s < 4; s++) {
                if (l == NAMES[idx(s)]) {
                    cur = s;
                    header = true;
                }
            }
            if (!header && cur >= 0) {
                sections[idx(cur)] += l + "\n";
            }
        }

        const std::array<NSEEL_CODEHANDLE *, 4> out = {&init, &slider, &block, &sample};
        for (int s = 0; s < 4; s++) {
            *out[idx(s)] = NSEEL_code_compile_ex(vm, sections[idx(s)].c_str(), 0, 0);
            if (!*out[idx(s)]) {
                const char *err = NSEEL_code_getcodeerror(vm);
                printf("section %d: %s\n", s, std::string(err ? err : "(null)").c_str());
                assert(false);
            }
        }
        NSEEL_code_execute(init);
    }

    ~Fx() {
        for (NSEEL_CODEHANDLE c : {init, slider, block, sample}) {
            NSEEL_code_free(c);
        }
        NSEEL_VM_free(vm);
    }

    // A voice's pitch changes: (seconds, MIDI pitch).
    using Changes = std::vector<std::pair<double, int>>;

    // Sets the parameters as ReaTrace sends them: width (cents), level (dB), the mode, then each
    // voice's changes, and runs @slider.
    void set(double width, double bgDb, const std::vector<Changes> &voices, bool duck = false) {
        *sliders[0] = width;
        *sliders[1] = bgDb;
        *sliders[2] = duck ? 1 : 0;
        for (int v = 0; v < ISOLATE_VOICES; v++) {
            const Changes c = v < static_cast<int>(voices.size()) ? voices[idx(v)] : Changes();
            const size_t at = idx(isolateParam(v));
            *sliders[at] = static_cast<double>(c.size());
            for (size_t i = 0; i < c.size(); i++) {
                *sliders[at + 1 + 2 * i] = c[i].first;
                *sliders[at + 2 + 2 * i] = c[i].second;
            }
        }
        NSEEL_code_execute(slider);
    }

    // Runs x through the effect, block by block as REAPER would, the same signal on both channels.
    std::vector<float> run(std::span<const float> x) {
        std::vector<float> y(x.size());
        for (size_t b = 0; b < x.size(); b += BLOCK) {
            *playPos = static_cast<double>(b) / SR;
            NSEEL_code_execute(block);
            for (size_t i = b; i < std::min(x.size(), b + BLOCK); i++) {
                *spl0 = *spl1 = static_cast<double>(x[i]);
                NSEEL_code_execute(sample);
                assert(*spl0 == *spl1);
                y[i] = static_cast<float>(*spl0);
            }
        }
        return y;
    }
};

// The frequency of a MIDI pitch.
static double hz(double pitch) { return 440 * pow(2, (pitch - 69) / 12); }

// a sung-ish tone: 1/k harmonics, optional ±cents vibrato at 5.5 Hz
static std::vector<float> tone(double pitch, double seconds, double vibratoCents = 0) {
    std::vector<float> x(static_cast<size_t>(seconds * SR));
    double ph = 0;
    for (size_t i = 0; i < x.size(); i++) {
        const double vibrato = sin(2 * M_PI * 5.5 * static_cast<double>(i) / SR);
        const double f = hz(pitch) * pow(2, vibratoCents / 1200 * vibrato);
        ph += 2 * M_PI * f / SR;

        double s = 0;
        for (int k = 1; k * hz(pitch) < 16000; k++) { // harmonics below 16 kHz
            s += sin(k * ph) / k;
        }
        x[i] = static_cast<float>(0.2 * s);
    }
    return x;
}

// level of y relative to x in dB over [a, b) seconds
static double gainDb(std::span<const float> x, std::span<const float> y, double a, double b) {
    double ex = 0, ey = 0;
    for (size_t i = static_cast<size_t>(a * SR); i < static_cast<size_t>(b * SR) && i < x.size();
         i++) {
        ex += static_cast<double>(x[i]) * static_cast<double>(x[i]);
        ey += static_cast<double>(y[i]) * static_cast<double>(y[i]);
    }
    return 10 * log10(ey / ex);
}

int main() {
    NSEEL_init();
    NSEEL_addfunc_retval("slider", 1, NSEEL_PProc_THIS, &Fx::sliderByIndex);

    // no changes: everything passes untouched
    {
        Fx fx;
        fx.set(100, -24, {});
        const std::vector<float> x = tone(57, 0.5);
        const std::vector<float> y = fx.run(x);
        assert(x == y);
    }

    // following A3: A3 (with vibrato) is kept, a note a semitone or a minor third away is not
    {
        Fx fx;
        fx.set(100, -60, {{{0, 57}}});
        const std::vector<float> a = tone(57, 1.5, 40);
        const std::vector<float> b = tone(58, 1.5);
        const std::vector<float> c = tone(60, 1.5);
        const double ka = gainDb(a, fx.run(a), 0.5, 1.5);

        // a fresh effect for each, so no state carries over
        Fx fb, fc;
        fb.set(100, -60, {{{0, 57}}});
        fc.set(100, -60, {{{0, 57}}});
        const double kb = gainDb(b, fb.run(b), 0.5, 1.5);
        const double kc = gainDb(c, fc.run(c), 0.5, 1.5);
        printf("isolate A3: A3 with vibrato %.1f dB, A#3 %.1f dB, C4 %.1f dB\n", ka, kb, kc);
        assert(ka > -2 && kb < -10 && kc < -10);
    }

    // a pitch change at 1 s: before it C4 is filtered out, after it (and the glide) C4 passes
    {
        Fx fx;
        fx.set(100, -60, {{{0, 57}, {1, 60}}});
        const std::vector<float> c = tone(60, 2);
        const std::vector<float> y = fx.run(c);
        const double before = gainDb(c, y, 0.3, 0.95);
        const double after = gainDb(c, y, 1.1, 2);
        printf("isolate change at 1 s: C4 %.1f dB before, %.1f dB after\n", before, after);
        assert(before < -10 && after > -2);
    }

    // the background level: a tone between the bands comes through at about that level
    {
        Fx fx;
        fx.set(100, -24, {{{0, 57}}});
        std::vector<float> x(static_cast<size_t>(SR));
        for (size_t i = 0; i < x.size(); i++) { // a sine a tritone above A3
            x[i] = static_cast<float>(0.3 * sin(2 * M_PI * hz(63) * static_cast<double>(i) / SR));
        }
        const double g = gainDb(x, fx.run(x), 0.3, 1);
        printf("isolate background: %.1f dB\n", g);
        assert(fabs(g + 24) < 3);
    }

    // several voices: each one's note passes, another note doesn't, and a unison isn't louder
    {
        // the level of a tone at pitch through the effect following voices, dB
        auto kept = [](const std::vector<Fx::Changes> &voices, double pitch) {
            Fx fx;
            fx.set(100, -60, voices);
            const std::vector<float> x = tone(pitch, 1.5);
            return gainDb(x, fx.run(x), 0.5, 1.5);
        };
        const std::vector<Fx::Changes> harmony = {{{0, 57}}, {}, {{0, 64}}}; // voices 1 and 3
        const double a = kept(harmony, 57);
        const double e = kept(harmony, 64);
        const double d = kept(harmony, 62);
        const double unison = kept({{{0, 57}}, {{0, 57}}}, 57);
        const double octave = kept({{{0, 57}}, {{0, 45}}}, 57);
        printf(
            "isolate A3 + E4: A3 %.1f dB, E4 %.1f dB, D4 %.1f dB; unison %.1f dB, octave %.1f dB\n",
            a, e, d, unison, octave);
        assert(a > -2 && e > -2 && d < -8 && fabs(unison) < 1.5 && fabs(octave) < 1.5);
    }

    // A scheduled note should leave the rests on both sides untouched.
    {
        Fx fx;
        fx.set(100, -24, {{{1, 57}, {1.5, -1}}}, true);
        const auto x = tone(57, 2.1);
        const auto y = fx.run(x);
        assert(gainDb(x, y, 0.3, 0.9) == 0);
        assert(gainDb(x, y, 1.1, 1.4) < -10);
        assert(gainDb(x, y, 1.6, 2.0) == 0);
    }

    // ducking A3: A3 (with vibrato) comes through near the level, C4 and a sine between the
    // bands pass
    {
        auto through = [](const std::vector<float> &x) {
            Fx fx;
            fx.set(100, -24, {{{0, 57}}}, true);
            return gainDb(x, fx.run(x), 0.5, 1.5);
        };
        std::vector<float> sine(static_cast<size_t>(1.5 * SR));
        for (size_t i = 0; i < sine.size(); i++) { // a tritone above A3
            sine[i] =
                static_cast<float>(0.3 * sin(2 * M_PI * hz(63) * static_cast<double>(i) / SR));
        }
        const double a = through(tone(57, 1.5, 40));
        const double c = through(tone(60, 1.5));
        const double between = through(sine);
        printf("duck A3: A3 with vibrato %.1f dB, C4 %.1f dB, between %.1f dB\n", a, c, between);
        assert(a < -10 && c > -6 && fabs(between) < 1.5);
    }

    printf("ok\n");
}
