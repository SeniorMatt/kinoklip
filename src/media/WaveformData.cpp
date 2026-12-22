// SPDX-License-Identifier: GPL-3.0-or-later
// WaveformData — peak computation from AudioDecoder output and the binary cache file format.
#include "media/WaveformData.h"

#include "media/AudioDecoder.h"

#include <QDataStream>
#include <QElapsedTimer>
#include <QFile>
#include <QSaveFile>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace kk::media {

namespace {

/// Blocks computed per AudioDecoder::read() call (bigger = fewer calls, more memory).
constexpr int kPeaksPerRead = 100;

/// File format identification ("CWWF") and version; bump the version when the layout or the
/// meaning of the stored values changes (older files are then recomputed).
/// 1: qint8 min/max per 10 ms. 2: qint16 min/max and RMS per 5 ms. 3: band RMS added.
constexpr quint32 kWaveformMagic = 0x43575746;
constexpr quint32 kWaveformVersion = 3;

/// Each summary level merges this many blocks of the level below.
constexpr int kLevelFactor = 4;

/// Maps a sample in [-1, 1] to the stored range [-kWaveformScale, kWaveformScale].
qint16 toStored(float sample)
{
    return qint16(std::lround(std::clamp(sample, -1.0f, 1.0f) * float(kWaveformScale)));
}

/// The band edges (Hz).
constexpr double kBassHz = 250.0;
constexpr double kHighHz = 4000.0;

/// Second order Butterworth filter (12 dB per octave).
struct Biquad
{
    float b0 = 0, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    float z1 = 0, z2 = 0;
    Biquad(double hz, bool highPass)
    {
        const double w = 2.0 * std::numbers::pi * hz / AudioDecoder::kSampleRate;
        const double alpha = std::sin(w) / std::sqrt(2.0);
        const double cw = std::cos(w);
        const double a0 = 1.0 + alpha;
        const double edge = (highPass ? 1.0 + cw : 1.0 - cw) / (2.0 * a0);
        b0 = b2 = float(edge);
        b1 = float((highPass ? -2.0 : 2.0) * edge);
        a1 = float(-2.0 * cw / a0);
        a2 = float((1.0 - alpha) / a0);
    }
    float run(float x)
    {
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

/// One channel split into bass, mids and highs.
struct Bands
{
    Biquad low {kBassHz, false};
    Biquad midLow {kBassHz, true};
    Biquad midHigh {kHighHz, false};
    Biquad high {kHighHz, true};
    void add(float x, double* sum)
    {
        // (The tiny offset keeps the filter state out of the slow denormal numbers.)
        x += 1e-15f;
        const double l = low.run(x);
        const double m = midHigh.run(midLow.run(x));
        const double h = high.run(x);
        sum[0] += l * l;
        sum[1] += m * m;
        sum[2] += h * h;
    }
};

quint8 toBandByte(double rms)
{
    return quint8(std::lround(std::sqrt(std::clamp(rms, 0.0, 1.0)) * 255.0));
}

float bandMeanSquare(quint8 v)
{
    const float rms = float(v) * float(v) / (255.0f * 255.0f);
    return rms * rms;
}

} // namespace

WaveformBands WaveformData::bandRange(double t0Us, double t1Us) const
{
    if (!hasBands() || !(t1Us >= t0Us))
        return {};
    const int n = size();
    const double perUs = peaksPerSecond / 1e6;
    const double b0 = t0Us * perUs;
    const double b1 = t1Us * perUs;
    auto base = [this](int i) {
        return std::array<float, 3> {
            bandMeanSquare(bandLow[i]), bandMeanSquare(bandMid[i]), bandMeanSquare(bandHigh[i])};
    };
    std::array<double, 3> sum {};
    double weight = 0.0;
    auto add = [&](const std::array<float, 3>& v, double w) {
        for (size_t k = 0; k < 3; ++k)
            sum[k] += double(v[k]) * w;
        weight += w;
    };
    if (b1 - b0 < 1.0) {
        const double c = 0.5 * (b0 + b1) - 0.5;
        if (c < -0.5 || c > n - 0.5)
            return {};
        const int i = int(std::floor(c));
        const double f = c - i;
        add(base(std::clamp(i, 0, n - 1)), 1 - f);
        add(base(std::clamp(i + 1, 0, n - 1)), f);
    } else {
        int i0 = std::clamp(int(std::floor(b0)), 0, n);
        int i1 = std::clamp(int(std::ceil(b1)), 0, n);
        double blocks = 1.0;
        for (size_t lvl = 0; i0 < i1; ++lvl, blocks *= kLevelFactor) {
            auto take = [&](int i) {
                add(lvl == 0 ? base(i) : bandLevels[lvl - 1][size_t(i)], blocks);
            };
            if (lvl >= bandLevels.size()) {
                for (int i = i0; i < i1; ++i)
                    take(i);
                break;
            }
            while (i0 < i1 && i0 % kLevelFactor != 0)
                take(i0++);
            while (i0 < i1 && i1 % kLevelFactor != 0)
                take(--i1);
            i0 /= kLevelFactor;
            i1 /= kLevelFactor;
        }
    }
    if (weight <= 0)
        return {};
    return {float(std::sqrt(sum[0] / weight)), float(std::sqrt(sum[1] / weight)),
        float(std::sqrt(sum[2] / weight))};
}

void WaveformData::buildLevels()
{
    levels.clear();
    bandLevels.clear();
    const int n = size();
    if (hasBands()) {
        size_t below = size_t(n);
        while (below > size_t(kLevelFactor)) {
            std::vector<std::array<float, 3>> up((below + kLevelFactor - 1) / kLevelFactor);
            for (size_t j = 0; j < up.size(); ++j) {
                const size_t a = j * kLevelFactor;
                const size_t b = std::min(below, a + kLevelFactor);
                std::array<float, 3> sum {};
                for (size_t i = a; i < b; ++i) {
                    const std::array<float, 3> v = bandLevels.empty()
                        ? std::array<float, 3> {bandMeanSquare(bandLow[int(i)]),
                              bandMeanSquare(bandMid[int(i)]), bandMeanSquare(bandHigh[int(i)])}
                        : bandLevels.back()[i];
                    for (size_t k = 0; k < 3; ++k)
                        sum[k] += v[k];
                }
                for (size_t k = 0; k < 3; ++k)
                    up[j][k] = sum[k] / float(b - a);
            }
            below = up.size();
            bandLevels.push_back(std::move(up));
        }
    }
    if (n == 0 || maxL.size() != n || minR.size() != n || maxR.size() != n
        || rmsL.size() != n || rmsR.size() != n)
        return;
    constexpr float kInv = 1.0f / float(kWaveformScale);
    Level base;
    base.peak.resize(size_t(n));
    base.meanSquare.resize(size_t(n));
    for (int i = 0; i < n; ++i) {
        const int peak = std::max({-int(minL[i]), int(maxL[i]), -int(minR[i]), int(maxR[i])});
        base.peak[size_t(i)] = float(peak) * kInv;
        const float l = float(rmsL[i]) * kInv;
        const float r = float(rmsR[i]) * kInv;
        base.meanSquare[size_t(i)] = 0.5f * (l * l + r * r);
    }
    levels.push_back(std::move(base));
    while (levels.back().peak.size() > size_t(kLevelFactor)) {
        const Level& below = levels.back();
        const size_t m = below.peak.size();
        Level up;
        up.peak.resize((m + kLevelFactor - 1) / kLevelFactor);
        up.meanSquare.resize(up.peak.size());
        for (size_t j = 0; j < up.peak.size(); ++j) {
            const size_t a = j * kLevelFactor;
            const size_t b = std::min(m, a + kLevelFactor);
            float peak = 0.0f;
            float sum = 0.0f;
            for (size_t i = a; i < b; ++i) {
                peak = std::max(peak, below.peak[i]);
                sum += below.meanSquare[i];
            }
            up.peak[j] = peak;
            up.meanSquare[j] = sum / float(b - a);
        }
        levels.push_back(std::move(up));
    }
}

WaveformColumn WaveformData::range(double t0Us, double t1Us) const
{
    if (levels.empty() || levels[0].peak.empty() || !(t1Us >= t0Us))
        return {};
    const Level& base = levels[0];
    const int n = int(base.peak.size());
    const double perUs = peaksPerSecond / 1e6;
    const double b0 = t0Us * perUs;
    const double b1 = t1Us * perUs;
    if (b1 - b0 < 1.0) {
        // Narrower than a block (zoomed in): linear between the block centres.
        const double c = 0.5 * (b0 + b1) - 0.5;
        if (c < -0.5 || c > n - 0.5)
            return {};
        const int i = int(std::floor(c));
        const float f = float(c - i);
        const int ia = std::clamp(i, 0, n - 1);
        const int ib = std::clamp(i + 1, 0, n - 1);
        const float peak = base.peak[size_t(ia)] * (1 - f) + base.peak[size_t(ib)] * f;
        const float ms = base.meanSquare[size_t(ia)] * (1 - f) + base.meanSquare[size_t(ib)] * f;
        return {peak, std::sqrt(ms)};
    }
    // Every block the range touches, read from the coarsest levels that fit exactly: the
    // unaligned ends at each level, the aligned middle one level up.
    int i0 = std::clamp(int(std::floor(b0)), 0, n);
    int i1 = std::clamp(int(std::ceil(b1)), 0, n);
    float peak = 0.0f;
    double sum = 0.0;
    double weight = 0.0;
    double blocks = 1.0; // blocks per entry at this level
    for (size_t lvl = 0; lvl < levels.size() && i0 < i1; ++lvl, blocks *= kLevelFactor) {
        const Level& L = levels[lvl];
        const bool top = lvl + 1 == levels.size();
        auto take = [&](int i) {
            peak = std::max(peak, L.peak[size_t(i)]);
            sum += double(L.meanSquare[size_t(i)]) * blocks;
            weight += blocks;
        };
        if (top) {
            for (int i = i0; i < i1; ++i)
                take(i);
            break;
        }
        while (i0 < i1 && i0 % kLevelFactor != 0)
            take(i0++);
        while (i0 < i1 && i1 % kLevelFactor != 0)
            take(--i1);
        i0 /= kLevelFactor;
        i1 /= kLevelFactor;
    }
    return {peak, weight > 0 ? float(std::sqrt(sum / weight)) : 0.0f};
}

qint64 WaveformData::memoryBytes() const
{
    qint64 bytes = qint64(size()) * 6 * qint64(sizeof(qint16));
    for (const Level& L : levels)
        bytes += qint64(L.peak.size() + L.meanSquare.size()) * qint64(sizeof(float));
    bytes += qint64(bandLow.size() + bandMid.size() + bandHigh.size());
    for (const auto& L : bandLevels)
        bytes += qint64(L.size() * sizeof(std::array<float, 3>));
    return bytes;
}

int waveformPeaksPerSecond(int64_t lengthSamples)
{
    constexpr int kSteps[] = {kWaveformPeaksPerSecond, 100, 50, 25, 10, 5, 2, 1};
    for (const int pps : kSteps) {
        const int64_t blocks = (lengthSamples + AudioDecoder::kSampleRate / pps - 1)
            / (AudioDecoder::kSampleRate / pps);
        if (blocks <= kMaxWaveformBlocks)
            return pps;
    }
    return 1;
}

std::shared_ptr<WaveformData> computeWaveform(const QString& path,
    const std::atomic<bool>* cancel, QString* error, int audioTrack,
    const WaveformProgress& progress, int progressIntervalMs)
{
    AudioDecoder decoder;
    if (!decoder.open(path, error, audioTrack)) {
        return nullptr;
    }
    const int64_t length = decoder.lengthSamples();
    const int peaksPerSecond = waveformPeaksPerSecond(length);
    const int kSamplesPerPeak = AudioDecoder::kSampleRate / peaksPerSecond;
    const int peakCount = int((length + kSamplesPerPeak - 1) / kSamplesPerPeak);

    auto data = std::make_shared<WaveformData>();
    data->peaksPerSecond = peaksPerSecond;
    for (QVector<qint16>* v :
        {&data->minL, &data->maxL, &data->minR, &data->maxR, &data->rmsL, &data->rmsR})
        v->resize(peakCount);
    for (QVector<quint8>* v : {&data->bandLow, &data->bandMid, &data->bandHigh})
        v->resize(peakCount);
    Bands bandsL, bandsR;

    std::vector<float> block(size_t(kSamplesPerPeak) * kPeaksPerRead * AudioDecoder::kChannels);
    QElapsedTimer sinceProgress;
    sinceProgress.start();
    for (int first = 0; first < peakCount; first += kPeaksPerRead) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            if (error) {
                *error = QStringLiteral("Cancelled");
            }
            return nullptr;
        }
        const int count = std::min(kPeaksPerRead, peakCount - first);
        decoder.read(int64_t(first) * kSamplesPerPeak, block.data(), count * kSamplesPerPeak);
        for (int p = 0; p < count; ++p) {
            const float* samples = block.data() + size_t(p) * kSamplesPerPeak * 2;
            float minL = 0, maxL = 0, minR = 0, maxR = 0;
            double sumL = 0, sumR = 0;
            double band[3] = {0, 0, 0};
            for (int i = 0; i < kSamplesPerPeak; ++i) {
                const float l = samples[2 * i];
                const float r = samples[2 * i + 1];
                minL = std::min(minL, l);
                maxL = std::max(maxL, l);
                minR = std::min(minR, r);
                maxR = std::max(maxR, r);
                sumL += double(l) * l;
                sumR += double(r) * r;
                bandsL.add(l, band);
                bandsR.add(r, band);
            }
            const int k = first + p;
            data->minL[k] = toStored(minL);
            data->maxL[k] = toStored(maxL);
            data->minR[k] = toStored(minR);
            data->maxR[k] = toStored(maxR);
            data->rmsL[k] = toStored(float(std::sqrt(sumL / kSamplesPerPeak)));
            data->rmsR[k] = toStored(float(std::sqrt(sumR / kSamplesPerPeak)));
            data->bandLow[k] = toBandByte(std::sqrt(band[0] / (2 * kSamplesPerPeak)));
            data->bandMid[k] = toBandByte(std::sqrt(band[1] / (2 * kSamplesPerPeak)));
            data->bandHigh[k] = toBandByte(std::sqrt(band[2] / (2 * kSamplesPerPeak)));
        }
        const int done = first + count;
        if (progress && done < peakCount && sinceProgress.elapsed() >= progressIntervalMs) {
            sinceProgress.restart();
            auto part = std::make_shared<WaveformData>();
            part->peaksPerSecond = peaksPerSecond;
            part->minL = data->minL.first(done);
            part->maxL = data->maxL.first(done);
            part->minR = data->minR.first(done);
            part->maxR = data->maxR.first(done);
            part->rmsL = data->rmsL.first(done);
            part->rmsR = data->rmsR.first(done);
            part->bandLow = data->bandLow.first(done);
            part->bandMid = data->bandMid.first(done);
            part->bandHigh = data->bandHigh.first(done);
            part->buildLevels();
            progress(part);
        }
    }
    data->buildLevels();
    return data;
}

bool saveWaveform(const WaveformData& data, const QString& filePath)
{
    QSaveFile file(filePath); // atomic: readers never see a half-written file
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    QDataStream out(&file);
    out.setVersion(QDataStream::Qt_6_4);
    out << kWaveformMagic << kWaveformVersion << qint32(data.peaksPerSecond) << data.minL
        << data.maxL << data.minR << data.maxR << data.rmsL << data.rmsR
        << data.bandLow << data.bandMid << data.bandHigh;
    return out.status() == QDataStream::Ok && file.commit();
}

std::shared_ptr<WaveformData> loadWaveform(const QString& filePath)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return nullptr;
    }
    QDataStream in(&file);
    in.setVersion(QDataStream::Qt_6_4);
    quint32 magic = 0, version = 0;
    qint32 peaksPerSecond = 0;
    in >> magic >> version >> peaksPerSecond;
    if (magic != kWaveformMagic || version != kWaveformVersion || peaksPerSecond <= 0) {
        return nullptr;
    }
    auto data = std::make_shared<WaveformData>();
    data->peaksPerSecond = peaksPerSecond;
    in >> data->minL >> data->maxL >> data->minR >> data->maxR >> data->rmsL >> data->rmsR
        >> data->bandLow >> data->bandMid >> data->bandHigh;
    const int n = data->size();
    if (in.status() != QDataStream::Ok || data->maxL.size() != n || data->minR.size() != n
        || data->maxR.size() != n || data->rmsL.size() != n || data->rmsR.size() != n || (!data->bandLow.isEmpty() && !data->hasBands())) {
        return nullptr;
    }
    data->buildLevels();
    return data;
}

} // namespace kk::media
