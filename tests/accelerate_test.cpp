// Self-check for the Accelerate stand-ins (dsp/accelerate.h): run `build/accelerate_test`. They
// are checked against plain DFTs and matrix products, and on macOS against Accelerate itself.
#include <array>
#include <cassert>
#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <vector>

#include "dsp/accelerate.h"
#include "index.h"

using C = std::complex<double>;

static std::vector<float> noise(size_t n, unsigned seed) {
    std::vector<float> v(n);
    for (float &x : v) {
        seed = seed * 1664525u + 1013904223u;
        x = static_cast<float>(seed >> 8) / static_cast<float>(1 << 24) - 0.5f;
    }
    return v;
}

static C dft(const std::vector<C> &x, size_t k, int sign) {
    C sum = 0;
    for (size_t i = 0; i < x.size(); i++) {
        sum += x[i] *
               std::polar(1.0, sign * 2 * std::numbers::pi * static_cast<double>(i * k % x.size()) /
                                   static_cast<double>(x.size()));
    }
    return sum;
}

static bool near(float a, double b, double tol) { return fabs(static_cast<double>(a) - b) <= tol; }

int main() {
    // complex FFT, both directions, against the DFT
    for (int dir : {portable::kFFTDirection_Forward, portable::kFFTDirection_Inverse}) {
        const int LOG2N = 6, N = 1 << LOG2N;
        std::vector<float> re = noise(N, 1), im = noise(N, 2);
        std::vector<C> x(N);
        for (int i = 0; i < N; i++) {
            x[idx(i)] = C(static_cast<double>(re[idx(i)]), static_cast<double>(im[idx(i)]));
        }
        portable::DSPSplitComplex X = {re.data(), im.data()};
        portable::FFTSetup s = portable::vDSP_create_fftsetup(LOG2N, portable::kFFTRadix2);
        portable::vDSP_fft_zip(s, &X, 1, LOG2N, dir);
        portable::vDSP_destroy_fftsetup(s);
        for (int k = 0; k < N; k++) {
            const C want = dft(x, idx(k), dir == portable::kFFTDirection_Forward ? -1 : 1);
            assert(near(re[idx(k)], want.real(), 1e-4) && near(im[idx(k)], want.imag(), 1e-4));
        }
    }

    // real FFT, packed: twice the DFT, DC and Nyquist in bin 0
    {
        const int LOG2N = 7, N = 1 << LOG2N;
        const std::vector<float> x = noise(N, 3);
        std::vector<float> re(N / 2), im(N / 2);
        for (int i = 0; i < N / 2; i++) {
            re[idx(i)] = x[idx(2 * i)];
            im[idx(i)] = x[idx(2 * i + 1)];
        }
        portable::DSPSplitComplex X = {re.data(), im.data()};
        portable::FFTSetup s = portable::vDSP_create_fftsetup(LOG2N, portable::kFFTRadix2);
        portable::vDSP_fft_zrip(s, &X, 1, LOG2N, portable::kFFTDirection_Forward);
        portable::vDSP_destroy_fftsetup(s);
        std::vector<C> xc;
        xc.reserve(x.size());
        for (float v : x) {
            xc.emplace_back(static_cast<double>(v));
        }
        assert(near(re[0], 2 * dft(xc, 0, -1).real(), 1e-4));
        assert(near(im[0], 2 * dft(xc, N / 2, -1).real(), 1e-4));
        for (int k = 1; k < N / 2; k++) {
            const C want = 2.0 * dft(xc, idx(k), -1);
            assert(near(re[idx(k)], want.real(), 1e-4) && near(im[idx(k)], want.imag(), 1e-4));
        }

#ifdef __APPLE__ // the same packing as Accelerate's
        std::vector<float> are(N / 2), aim(N / 2);
        for (int i = 0; i < N / 2; i++) {
            are[idx(i)] = x[idx(2 * i)];
            aim[idx(i)] = x[idx(2 * i + 1)];
        }
        DSPSplitComplex A = {are.data(), aim.data()};
        FFTSetup as = vDSP_create_fftsetup(LOG2N, kFFTRadix2);
        vDSP_fft_zrip(as, &A, 1, LOG2N, kFFTDirection_Forward);
        vDSP_destroy_fftsetup(as);
        for (int k = 0; k < N / 2; k++) {
            assert(near(re[idx(k)], static_cast<double>(are[idx(k)]), 1e-4) &&
                   near(im[idx(k)], static_cast<double>(aim[idx(k)]), 1e-4));
        }
#endif
    }

    // matrix products, each transpose the estimator uses, with alpha and beta
    for (auto [ta, tb] :
         {std::pair{portable::CblasNoTrans, portable::CblasNoTrans},
          std::pair{portable::CblasNoTrans, portable::CblasTrans},
          std::pair{portable::CblasTrans, portable::CblasNoTrans}}) {
        const int M = 9, N = 37, K = 5; // whole 4 x 16 blocks and the edges
        const bool tA = ta == portable::CblasTrans, tB = tb == portable::CblasTrans;
        const int lda = tA ? M : K, ldb = tB ? K : N;
        const std::vector<float> A = noise(idx(M * K), 4), B = noise(idx(K * N), 5);
        std::vector<float> Cm = noise(idx(M * N), 6);
        const std::vector<float> C0 = Cm;
        portable::cblas_sgemm(portable::CblasRowMajor, ta, tb, M, N, K, 0.5f, A.data(), lda,
                              B.data(), ldb, 2.0f, Cm.data(), N);
        for (int i = 0; i < M; i++) {
            for (int j = 0; j < N; j++) {
                double sum = 0;
                for (int p = 0; p < K; p++) {
                    const float a = tA ? A[idx(p * lda + i)] : A[idx(i * lda + p)];
                    const float b = tB ? B[idx(j * ldb + p)] : B[idx(p * ldb + j)];
                    sum += static_cast<double>(a) * static_cast<double>(b);
                }
                assert(near(Cm[idx(i * N + j)],
                            0.5 * sum + 2.0 * static_cast<double>(C0[idx(i * N + j)]), 1e-5));
            }
        }
    }

    // element-wise: vdiv takes the divisor first
    {
        const std::array<float, 2> a = {6, 8}, b = {2, 4}, y = {0.5f, 2};
        std::array<float, 2> c{};
        portable::vDSP_vdiv(b.data(), 1, a.data(), 1, c.data(), 1, 2);
        assert(c[0] == 3 && c[1] == 2);
        const float one = 1;
        portable::vDSP_vsadd(a.data(), 1, &one, c.data(), 1, 2);
        assert(c[0] == 7 && c[1] == 9);
        portable::vDSP_vadd(a.data(), 1, b.data(), 1, c.data(), 1, 2);
        assert(c[0] == 8 && c[1] == 12);
        const int n = 2;
        portable::vvpowf(c.data(), y.data(), b.data(), &n);
        assert(near(c[0], sqrt(2.0), 1e-6) && c[1] == 16);
    }

    printf("ok\n");
    return 0;
}
