// VinylClean Studio — FFT (radix 2, in place; textbook algorithm). Original work.
#pragma once

#include <cmath>
#include <complex>
#include <vector>

namespace vcs {

constexpr double kPi = 3.14159265358979323846;

template <class T> class Fft {
public:
    explicit Fft(int n) : n_(n), tw_(size_t(n / 2)), rev_(size_t(n)) {
        for (int i = 0; i < n / 2; ++i) tw_[size_t(i)] = std::complex<T>(T(std::cos(2 * kPi * i / n)), T(-std::sin(2 * kPi * i / n)));
        int bits = 0;
        while ((1 << bits) < n) ++bits;
        for (int i = 0; i < n; ++i) { int r = 0; for (int b = 0; b < bits; ++b) if (i >> b & 1) r |= 1 << (bits - 1 - b); rev_[size_t(i)] = r; }
    }
    int size() const { return n_; }
    void forward(std::complex<T>* x) const {
        for (int i = 0; i < n_; ++i) if (rev_[size_t(i)] > i) std::swap(x[i], x[rev_[size_t(i)]]);
        for (int len = 2; len <= n_; len <<= 1) {
            const int h = len / 2, st = n_ / len;
            for (int i = 0; i < n_; i += len)
                for (int k = 0; k < h; ++k) {
                    const std::complex<T> w = tw_[size_t(k * st)], b = x[i + k + h];
                    const std::complex<T> v(b.real() * w.real() - b.imag() * w.imag(), b.real() * w.imag() + b.imag() * w.real());
                    x[i + k + h] = x[i + k] - v;
                    x[i + k] += v;
                }
        }
    }
    void inverse(std::complex<T>* x) const {   // scaled by 1/n
        for (int i = 0; i < n_; ++i) x[i] = std::conj(x[i]);
        forward(x);
        const T g = T(1) / T(n_);
        for (int i = 0; i < n_; ++i) x[i] = std::conj(x[i]) * g;
    }

private:
    int n_;
    std::vector<std::complex<T>> tw_;
    std::vector<int> rev_;
};

} // namespace vcs
