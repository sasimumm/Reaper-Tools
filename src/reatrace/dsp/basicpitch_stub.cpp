// basic-pitch runs through CoreML, so on Windows and Linux there is none: the estimator goes on
// without its confirmation (see analysis.cpp). ONNX Runtime could run the same model there.
#include "dsp/basicpitch.h"

bool runBasicPitch(const std::string &, std::span<const float>, int, BasicPitch &,
                   std::string *error, const std::function<bool(double)> &) {
    if (error) {
        *error = "not available on this platform";
    }
    return false;
}
