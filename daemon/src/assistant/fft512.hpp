#pragma once

#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>

namespace openstation {

// Iterative Cooley-Tukey radix-2 FFT for N = 512.
struct Radix2Fft512 {
    std::array<uint16_t, 512> bitrev{};
    std::array<std::complex<float>, 256> twiddles{};

    Radix2Fft512() {
        for (int i = 0; i < 512; ++i) {
            uint16_t x = static_cast<uint16_t>(i);
            uint16_t r = 0;
            for (int b = 0; b < 9; ++b) {
                r = static_cast<uint16_t>((r << 1) | (x & 1));
                x >>= 1;
            }
            bitrev[static_cast<size_t>(i)] = r;
        }
        for (int k = 0; k < 256; ++k) {
            const double ang = -2.0 * 3.14159265358979323846 * static_cast<double>(k) / 512.0;
            twiddles[static_cast<size_t>(k)] = {static_cast<float>(std::cos(ang)),
                                                static_cast<float>(std::sin(ang))};
        }
    }

    template<size_t Samples>
    void magnitude(const float* input, float* out_257) const {
        std::array<std::complex<float>, 512> buf{};
        static_assert(Samples <= 512);
        for (size_t i = 0; i < Samples; ++i) {
            buf[bitrev[static_cast<size_t>(i)]] = {input[i], 0.0f};
        }
        for (int len = 2; len <= 512; len <<= 1) {
            const int half = len >> 1;
            const int step = 512 / len;
            for (int start = 0; start < 512; start += len) {
                for (int k = 0; k < half; ++k) {
                    const auto u = buf[static_cast<size_t>(start + k)];
                    const auto v = buf[static_cast<size_t>(start + k + half)] * twiddles[static_cast<size_t>(k * step)];
                    buf[static_cast<size_t>(start + k)] = u + v;
                    buf[static_cast<size_t>(start + k + half)] = u - v;
                }
            }
        }
        for (int k = 0; k < 257; ++k) {
            const float re = buf[static_cast<size_t>(k)].real();
            const float im = buf[static_cast<size_t>(k)].imag();
            out_257[k] = std::sqrt(re * re + im * im);
        }
    }
};

} // namespace openstation
