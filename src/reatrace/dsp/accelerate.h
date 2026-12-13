// The few Accelerate calls the estimator uses: Apple's on macOS, plain C++ stand-ins (namespace
// portable, same names and semantics) elsewhere. accelerate_test checks one against the other.
#pragma once

#if defined(__APPLE__) && !defined(REATRACE_PORTABLE_ACCELERATE)
#define ACCELERATE_NEW_LAPACK
#include <Accelerate/Accelerate.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <thread>
#include <utility>
#include <vector>

#include "dsp/parallel.h"

namespace portable {

// raw pointers throughout, as Accelerate's interface
#pragma clang unsafe_buffer_usage begin

using vDSP_Length = size_t;
using vDSP_Stride = ptrdiff_t;
using FFTRadix = int;
using FFTDirection = int;
enum { kFFTRadix2 = 0 };
enum { kFFTDirection_Forward = 1, kFFTDirection_Inverse = -1 };
enum CBLAS_ORDER { CblasRowMajor = 101 };
enum CBLAS_TRANSPOSE { CblasNoTrans = 111, CblasTrans = 112 };

struct DSPSplitComplex {
    float *realp;
    float *imagp;
};
struct FFTSetupS {
    vDSP_Length log2n;
};
using FFTSetup = FFTSetupS *;

// row-major C = alpha op(A) op(B) + beta C; op(A) is M x K, op(B) is K x N. 4 x 16 blocks of C
// stay in registers through the sum over p (vectorised by the compiler; a transposed B is copied
// first), and large products split their rows over the cores. Accelerate's runs on Apple's matrix
// unit and is far faster there; elsewhere a BLAS (OpenBLAS) would be the next step if this is slow.
inline void cblas_sgemm(CBLAS_ORDER, CBLAS_TRANSPOSE ta, CBLAS_TRANSPOSE tb, int M, int N, int K,
                        float alpha, const float *A, int lda, const float *B, int ldb, float beta,
                        float *C, int ldc) {
    const auto at = [](int r, int c, int ld) {
        return static_cast<size_t>(r) * static_cast<size_t>(ld) + static_cast<size_t>(c);
    };
    std::vector<float> bt;
    if (tb == CblasTrans) {
        bt.resize(static_cast<size_t>(K) * static_cast<size_t>(N));
        for (int j = 0; j < N; j++) {
            for (int p = 0; p < K; p++) {
                bt[at(p, j, N)] = B[at(j, p, ldb)];
            }
        }
        B = bt.data();
        ldb = N;
    }
    const auto a = [&](int i, int p) {
        return alpha * (ta == CblasTrans ? A[at(p, i, lda)] : A[at(i, p, lda)]);
    };
    const int MR = 4, NR = 16;
    const int n16 = N - N % NR;
    auto rows = [&](int i0, int i1) { // i0 a multiple of MR
        for (int i = i0; i < i1; i++) {
            float *c = C + at(i, 0, ldc);
            for (int j = 0; j < N; j++) {
                c[j] = beta == 0 ? 0 : c[j] * beta;
            }
        }
        int i = i0;
        for (; i + MR <= i1; i += MR) {
            for (int j = 0; j < n16; j += NR) {
                float acc[MR][NR] = {};
                for (int p = 0; p < K; p++) {
                    const float *b = B + at(p, j, ldb);
                    for (int r = 0; r < MR; r++) {
                        const float ar = a(i + r, p);
                        for (int q = 0; q < NR; q++) {
                            acc[r][q] += ar * b[q];
                        }
                    }
                }
                for (int r = 0; r < MR; r++) {
                    float *c = C + at(i + r, j, ldc);
                    for (int q = 0; q < NR; q++) {
                        c[q] += acc[r][q];
                    }
                }
            }
        }
        for (int r = i0; r < i1; r++) { // the edges: columns past n16, rows past the last block
            for (int j = r < i ? n16 : 0; j < N; j++) {
                float sum = 0;
                for (int p = 0; p < K; p++) {
                    sum += a(r, p) * B[at(p, j, ldb)];
                }
                C[at(r, j, ldc)] += sum;
            }
        }
    };
    const int blocks = (M + MR - 1) / MR;
    const double flops = 2.0 * M * N * K;
    const int threads =
        flops < 2e7 ? 1
                    : std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, blocks);
    if (threads == 1) {
        rows(0, M);
        return;
    }
    std::atomic<bool> stop = false;
    parallel(threads, stop, [&](int t) {
        const int b0 = blocks * t / threads, b1 = blocks * (t + 1) / threads;
        rows(b0 * MR, std::min(M, b1 * MR));
    });
}

// the element-wise ones take strides; at stride 1 (all the estimator uses) a plain loop vectorises
inline void vDSP_vsadd(const float *A, vDSP_Stride IA, const float *B, float *C, vDSP_Stride IC,
                       vDSP_Length N) {
    const float b = *B;
    if (IA == 1 && IC == 1) {
        for (vDSP_Length i = 0; i < N; i++) {
            C[i] = A[i] + b;
        }
        return;
    }
    for (vDSP_Length i = 0; i < N; i++) {
        const ptrdiff_t k = static_cast<ptrdiff_t>(i);
        C[k * IC] = A[k * IA] + b;
    }
}

// C = A / B (vDSP takes the divisor first)
inline void vDSP_vdiv(const float *B, vDSP_Stride IB, const float *A, vDSP_Stride IA, float *C,
                      vDSP_Stride IC, vDSP_Length N) {
    if (IA == 1 && IB == 1 && IC == 1) {
        for (vDSP_Length i = 0; i < N; i++) {
            C[i] = A[i] / B[i];
        }
        return;
    }
    for (vDSP_Length i = 0; i < N; i++) {
        const ptrdiff_t k = static_cast<ptrdiff_t>(i);
        C[k * IC] = A[k * IA] / B[k * IB];
    }
}

inline void vDSP_vadd(const float *A, vDSP_Stride IA, const float *B, vDSP_Stride IB, float *C,
                      vDSP_Stride IC, vDSP_Length N) {
    if (IA == 1 && IB == 1 && IC == 1) {
        for (vDSP_Length i = 0; i < N; i++) {
            C[i] = A[i] + B[i];
        }
        return;
    }
    for (vDSP_Length i = 0; i < N; i++) {
        const ptrdiff_t k = static_cast<ptrdiff_t>(i);
        C[k * IC] = A[k * IA] + B[k * IB];
    }
}

// z = x^y
inline void vvpowf(float *z, const float *y, const float *x, const int *n) {
    for (int i = 0; i < *n; i++) {
        z[i] = std::pow(x[i], y[i]);
    }
}

inline FFTSetup vDSP_create_fftsetup(vDSP_Length log2n, FFTRadix) { return new FFTSetupS{log2n}; }
inline void vDSP_destroy_fftsetup(FFTSetup s) { delete s; }

// in place, unscaled; forward is exp(-i...), as vDSP
inline void vDSP_fft_zip(FFTSetup, const DSPSplitComplex *X, vDSP_Stride, vDSP_Length log2n,
                         FFTDirection dir) {
    const size_t n = size_t{1} << log2n;
    float *re = X->realp, *im = X->imagp;
    for (size_t i = 1, j = 0; i < n; i++) { // bit reversal
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j |= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double a = -2 * std::numbers::pi / static_cast<double>(len) * dir;
        for (size_t k = 0; k < len / 2; k++) {
            const float wr = static_cast<float>(std::cos(a * static_cast<double>(k)));
            const float wi = static_cast<float>(std::sin(a * static_cast<double>(k)));
            for (size_t i = k; i < n; i += len) {
                const size_t j = i + len / 2;
                const float tr = re[j] * wr - im[j] * wi, ti = re[j] * wi + im[j] * wr;
                re[j] = re[i] - tr;
                im[j] = im[i] - ti;
                re[i] += tr;
                im[i] += ti;
            }
        }
    }
}

// Forward real FFT of 2^log2n samples packed even/odd into re/im, as vDSP: twice the DFT in bins
// 1..n/2-1, 2 DC in re[0] and 2 Nyquist in im[0]. (Only forward is used.)
inline void vDSP_fft_zrip(FFTSetup s, const DSPSplitComplex *X, vDSP_Stride stride,
                          vDSP_Length log2n, FFTDirection) {
    vDSP_fft_zip(s, X, stride, log2n - 1, kFFTDirection_Forward);
    const size_t h = size_t{1} << (log2n - 1); // complex points
    float *re = X->realp, *im = X->imagp;
    const float dc = re[0] + im[0], nyq = re[0] - im[0];
    for (size_t k = 1; k <= h / 2; k++) {
        const size_t m = h - k;
        // Z[k] and Z[m] -> X[k] and X[m] (both at once, as the pair shares the same terms)
        const float er = (re[k] + re[m]) / 2, ei = (im[k] - im[m]) / 2;  // even part, at k
        const float orr = (im[k] + im[m]) / 2, oi = (re[m] - re[k]) / 2; // odd part, at k
        const double a = -std::numbers::pi * static_cast<double>(k) / static_cast<double>(h);
        const float wr = static_cast<float>(std::cos(a)), wi = static_cast<float>(std::sin(a));
        const float tr = orr * wr - oi * wi, ti = orr * wi + oi * wr;
        re[k] = 2 * (er + tr);
        im[k] = 2 * (ei + ti);
        if (m != k) {
            re[m] = 2 * (er - tr);
            im[m] = 2 * (ti - ei);
        }
    }
    re[0] = 2 * dc;
    im[0] = 2 * nyq;
}

#pragma clang unsafe_buffer_usage end

} // namespace portable

#if !defined(__APPLE__) || defined(REATRACE_PORTABLE_ACCELERATE) // the latter: to compare on macOS
using namespace portable;
#endif
