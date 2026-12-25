// Offline check of MusicRemix on real songs (raw f32le 48 kHz stereo files given as arguments).
#include "core/MusicRemix.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace kk;
namespace {
void fft(std::vector<std::complex<float>>& x)
{
    const size_t n = x.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j |= bit;
        if (i < j) std::swap(x[i], x[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double a = -2.0 * std::numbers::pi / double(len);
        const std::complex<float> step(float(std::cos(a)), float(std::sin(a)));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1, 0);
            for (size_t k = 0; k < len / 2; ++k) {
                const auto u = x[i + k], v = x[i + k + len / 2] * w;
                x[i + k] = u + v; x[i + k + len / 2] = u - v; w *= step;
            }
        }
    }
}
/// 24 log bands (dB) of 8192 samples from `at`.
std::array<double, 24> bands(const std::vector<float>& s, int64_t at)
{
    constexpr int n = 8192;
    std::vector<std::complex<float>> x(n);
    for (int i = 0; i < n; ++i) {
        const int64_t k = at + i;
        const float v = k >= 0 && 2 * k + 1 < int64_t(s.size()) ? 0.5f * (s[2 * k] + s[2 * k + 1]) : 0.0f;
        x[i] = v * float(0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / n));
    }
    fft(x);
    std::array<double, 24> out {};
    for (int b = 0; b < 24; ++b) {
        const double lo = 40 * std::pow(400.0, b / 24.0), hi = 40 * std::pow(400.0, (b + 1) / 24.0);
        double e = 1e-6;
        for (int k = int(lo * n / 48000); k <= int(hi * n / 48000); ++k) e += std::norm(x[k]);
        out[b] = 10 * std::log10(e);
    }
    return out;
}
/// How much the sound changes at sample `at`: level step (dB) and mean band difference (dB)
/// between the 170 ms before and after.
std::pair<double, double> jumpAt(const std::vector<float>& s, int64_t at)
{
    const auto a = bands(s, at - 8192), b = bands(s, at);
    double diff = 0, ea = 0, eb = 0;
    for (int i = 0; i < 24; ++i) {
        diff += std::abs(a[i] - b[i]) / 24;
        ea += std::pow(10, a[i] / 10); eb += std::pow(10, b[i] / 10);
    }
    return {std::abs(10 * std::log10(eb / ea)), diff};
}
double percentile(std::vector<double> v, double p)
{
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[size_t(p * (v.size() - 1))];
}
}

int main(int argc, char** argv)
{
    for (int f = 1; f < argc; ++f) {
        FILE* in = std::fopen(argv[f], "rb");
        std::vector<float> s;
        std::vector<float> buf(1 << 16);
        while (size_t n = std::fread(buf.data(), sizeof(float), buf.size(), in))
            s.insert(s.end(), buf.begin(), buf.begin() + n);
        std::fclose(in);
        const int64_t frames = int64_t(s.size() / 2);
        const remix::Analysis a = remix::analyze(s.data(), frames);
        std::printf("== %s  %.0f s: bpm %.2f, bars %d", argv[f], frames / 48000.0, a.bpm, a.bars());
#ifdef HAS_CONFIDENCE
        std::printf(", beats/bar %d, confidence %.2f (%s)", a.beatsPerBar, a.confidence, a.unsure() ? "UNSURE" : "sure");
#endif
        { // the strongest periods of a simple log-energy flux, as a second opinion
            std::vector<double> e, on;
            for (int64_t at = 0; at + 1024 < frames; at += 480) {
                const auto b = bands(s, at - 3584);
                double sum = 0;
                for (int i = 0; i < 24; ++i) { if (!e.empty()) sum += std::max(0.0, b[i] - e[i]); }
                e.assign(b.begin(), b.end());
                on.push_back(sum);
            }
            double mean = 0; for (double v : on) mean += v / on.size();
            for (double& v : on) v -= mean;
            std::vector<double> r;
            for (int lag = 0; lag < 500; ++lag) {
                double sum = 0;
                for (size_t i = 0; i + lag < on.size(); ++i) sum += on[i] * on[i + lag];
                r.push_back(sum / (on.size() - lag));
            }
            std::vector<std::pair<double, int>> peaks;
            for (int lag = 20; lag < 499; ++lag)
                if (r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1]) peaks.push_back({r[lag] / r[0], lag});
            std::sort(peaks.rbegin(), peaks.rend());
            std::printf("\n   periods (s:strength)");
            for (int i = 0; i < 7 && i < int(peaks.size()); ++i) std::printf(" %.2f:%.2f", peaks[i].second / 100.0, peaks[i].first);
            std::printf("\n");
        }
        if (!a.valid()) { std::printf(" -- invalid\n"); continue; }
        std::printf(", first bar %.3f s\n", a.barStarts[0] / 48000.0);
        std::vector<double> levels, spectra;
        for (int i = 1; i < a.bars(); ++i) {
            const auto [l, d] = jumpAt(s, std::max<int64_t>(0, a.barStarts[i] - 1440));
            levels.push_back(l); spectra.push_back(d);
        }
        std::printf("   ordinary bar lines: level median %.1f p90 %.1f dB; spectrum median %.1f p90 %.1f dB\n",
            percentile(levels, .5), percentile(levels, .9), percentile(spectra, .5), percentile(spectra, .9));
        for (double factor : {0.5, 1.5}) {
            const int count = int(a.bars() * factor);
            const auto order = remix::arrange(a.features, a.bars(), count, 0);
            // Render the order: pieces joined with a 60 ms equal power crossfade.
            std::vector<float> out(s.begin(), s.begin() + 2 * std::max<int64_t>(0, a.barStarts[0] - 1440));
            std::vector<int64_t> seams;
            const int64_t half = 1440;
            for (size_t i = 0; i < order.size(); ++i) {
                const auto line = [&](int b) { return std::max<int64_t>(0, a.barStarts[b] - 1440); };
                const int64_t from = line(order[i]), to = line(order[i] + 1);
                const bool jump = i > 0 && order[i] != order[i - 1] + 1;
                const int64_t seam = int64_t(out.size() / 2);
                out.insert(out.end(), s.begin() + 2 * from, s.begin() + 2 * to);
                if (!jump) continue;
                seams.push_back(seam);
                const int64_t before = line(order[i - 1] + 1);
                for (int64_t k = -half; k < half; ++k) {
                    const double t = double(k + half) / (2 * half);
                    for (int c = 0; c < 2; ++c) {
                        const int64_t o = 2 * (before + k) + c, n = 2 * (from + k) + c, w = 2 * (seam + k) + c;
                        if (o < 0 || n < 0 || o >= int64_t(s.size()) || n >= int64_t(s.size()) || w < 0 || w >= int64_t(out.size())) continue;
                        out[w] = float(s[o] * std::cos(t * std::numbers::pi / 2) + s[n] * std::sin(t * std::numbers::pi / 2));
                    }
                }
            }
            std::vector<double> l2, d2;
            int audible = 0;
            for (int64_t seam : seams) {
                const auto [l, d] = jumpAt(out, seam);
                l2.push_back(l); d2.push_back(d);
                audible += l > percentile(levels, .9) + 1.0 || d > percentile(spectra, .9) + 1.0;
            }
            std::printf("   x%.1f: %d bars, %zu jumps, level median %.1f max %.1f, spectrum median %.1f max %.1f, worse than the song's own p90+1: %d; order",
                factor, int(order.size()), seams.size(), percentile(l2, .5), percentile(l2, 1),
                percentile(d2, .5), percentile(d2, 1), audible);
            for (size_t i = 0; i < order.size(); ++i)
                if (i > 0 && order[i] != order[i - 1] + 1) std::printf(" %d>%d", order[i - 1], order[i]);
            std::printf("\n");
        }
    }
}
