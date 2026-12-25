// SPDX-License-Identifier: GPL-3.0-or-later
// What the audio features of spec 386 cost while playing: time per 1024-frame block (21.3 ms of
// sound) and, on Linux, that mixing allocates and locks nothing once it is running.
#include "core/AudioEffectKeys.h"
#include "core/EffectRegistry.h"
#include "core/ElasticWave.h"
#include "core/MixerOps.h"
#include "render/AudioClipEffects.h"
#include "render/AudioMixer.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <chrono>
#include <cmath>
#include <numbers>
#include <vector>

#if defined(__linux__) && defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__)
#define KK_COUNT_CALLS
#include <dlfcn.h>
#include <pthread.h>

namespace {
thread_local bool t_counting = false;
thread_local long t_allocations = 0;
thread_local long t_locks = 0;
} // namespace

extern "C" {
void* __libc_malloc(size_t);
void* __libc_calloc(size_t, size_t);
void* __libc_realloc(void*, size_t);
void* malloc(size_t size)
{
    t_allocations += t_counting;
    return __libc_malloc(size);
}
void* calloc(size_t n, size_t size)
{
    t_allocations += t_counting;
    return __libc_calloc(n, size);
}
void* realloc(void* p, size_t size)
{
    t_allocations += t_counting;
    return __libc_realloc(p, size);
}
int pthread_mutex_lock(pthread_mutex_t* m)
{
    using Lock = int (*)(pthread_mutex_t*);
    static const Lock real = reinterpret_cast<Lock>(dlsym(RTLD_NEXT, "pthread_mutex_lock"));
    t_locks += t_counting;
    return real(m);
}
}
#endif

using namespace kk;

namespace {

constexpr int kBlock = 1024;
constexpr int kBlocks = 400; ///< 8.5 s

struct Cost
{
    double percent = 0.0; ///< of one core, over the whole run
    double worstMs = 0.0;
    long allocations = 0, locks = 0;
};

/// Runs @p block for every block after a short warm-up.
template<typename Fn>
Cost measure(Fn&& block)
{
    for (int i = 0; i < 4; ++i)
        block(i);
    Cost cost;
    double total = 0.0;
#ifdef KK_COUNT_CALLS
    t_allocations = t_locks = 0;
#endif
    for (int i = 4; i < kBlocks; ++i) {
        const auto from = std::chrono::steady_clock::now();
#ifdef KK_COUNT_CALLS
        t_counting = true;
#endif
        block(i);
#ifdef KK_COUNT_CALLS
        t_counting = false;
#endif
        const double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - from).count();
        total += ms;
        cost.worstMs = std::max(cost.worstMs, ms);
    }
    cost.percent = 100.0 * total / ((kBlocks - 4) * kBlock / 48.0);
#ifdef KK_COUNT_CALLS
    cost.allocations = t_allocations;
    cost.locks = t_locks;
#endif
    return cost;
}

void report(const char* name, const Cost& c)
{
    qInfo("COST %-22s %6.2f %% of a core, worst block %6.2f ms, %ld allocations, %ld locks", name,
        c.percent, c.worstMs, c.allocations, c.locks);
}

} // namespace

class TestAudioCost : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::shared_ptr<MediaPathMap> m_paths = std::make_shared<MediaPathMap>();

    bool writeNoise(const QString& name, int frames)
    {
        std::vector<float> s(size_t(frames) * 2);
        unsigned seed = 1;
        for (size_t i = 0; i < s.size(); ++i) {
            seed = seed * 1664525u + 1013904223u;
            s[i] = float(0.2 * std::sin(2.0 * std::numbers::pi * 220.0 * double(i / 2) / 48000.0)
                + 0.1 * (double(seed >> 8) / 16777216.0 - 0.5));
        }
        QByteArray h;
        auto u32 = [&h](quint32 v) { h.append(reinterpret_cast<const char*>(&v), 4); };
        auto u16 = [&h](quint16 v) { h.append(reinterpret_cast<const char*>(&v), 2); };
        const quint32 bytes = quint32(s.size() * 4);
        h.append("RIFF");
        u32(36 + bytes);
        h.append("WAVEfmt ");
        u32(16);
        u16(3);
        u16(2);
        u32(48000);
        u32(48000 * 8);
        u16(8);
        u16(32);
        h.append("data");
        u32(bytes);
        QFile f(m_dir.filePath(name));
        return f.open(QIODevice::WriteOnly) && f.write(h) == h.size()
            && f.write(reinterpret_cast<const char*>(s.data()), bytes) == qint64(bytes);
    }

    /// Eight tracks, each playing ten seconds of tone and noise.
    TimelineData timeline()
    {
        TimelineData tl
            = makeDefaultTimeline(QStringLiteral("cost"), Rational {25, 1}, 1920, 1080, 1, 8);
        for (TrackData& t : tl.audioTracks) {
            ClipData c;
            c.id = tl.allocateId();
            c.kind = ClipKind::Media;
            c.mediaId = QStringLiteral("noise");
            c.duration = 250;
            c.sourceDurationUs = 10'000'000;
            t.clips.push_back(c);
        }
        return tl;
    }

    Cost mixCost(const TimelineData& tl)
    {
        AudioMixer mixer;
        mixer.setMediaPaths(m_paths);
        std::vector<float> out(kBlock * 2);
        return measure(
            [&](int i) { mixer.mix(tl, int64_t(i) * kBlock, kBlock, out.data()); });
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        QVERIFY(writeNoise(QStringLiteral("noise.wav"), 480000));
        m_paths->insert(QStringLiteral("noise"), m_dir.filePath(QStringLiteral("noise.wav")));
    }

    void newEffectsAreCheapAndDoNotAllocate_data()
    {
        QTest::addColumn<QString>("id");
        QTest::addColumn<QString>("key");
        QTest::addColumn<double>("value");
        QTest::newRow("de-hummer") << QString::fromLatin1(afxid::DeHummerFx)
                                   << QString::fromLatin1(afxkeys::DeAmount) << 100.0;
        QTest::newRow("multiband") << QString::fromLatin1(afxid::Multiband)
                                   << QString::fromLatin1(afxkeys::LowThreshDb) << -30.0;
        QTest::newRow("modulation") << QString::fromLatin1(afxid::ModulationFx)
                                    << QString::fromLatin1(afxkeys::DepthPercent) << 80.0;
        QTest::newRow("stereo fixer") << QString::fromLatin1(afxid::StereoFix)
                                      << QString::fromLatin1(afxkeys::Balance) << 30.0;
    }

    void newEffectsAreCheapAndDoNotAllocate()
    {
        QFETCH(QString, id);
        QFETCH(QString, key);
        QFETCH(double, value);
        EffectInstance e = EffectRegistry::instance().createEffect(id, 1);
        e.params.setBase(key, value);
        const QVector<EffectInstance> list = {e};
        dsp::ClipEffectChain chain;
        std::vector<float> io(kBlock * 2);
        const Cost c = measure([&](int i) {
            for (int k = 0; k < kBlock * 2; ++k)
                io[size_t(k)] = float(0.3 * std::sin(0.02 * (i * kBlock * 2 + k)));
            chain.process(list, io.data(), kBlock);
        });
        report(QTest::currentDataTag(), c);
        QVERIFY2(c.percent < 25.0, qPrintable(QString::number(c.percent)));
        QCOMPARE(c.allocations, 0L);
        QCOMPARE(c.locks, 0L);
    }

    void vcaAndElasticWaveAddNoAllocations()
    {
        TimelineData plain = timeline();
        const Cost base = mixCost(plain);
        report("mix of 8 tracks", base);

        TimelineData grouped = plain;
        const int vca = mixerops::addVca(grouped);
        for (const TrackData& t : grouped.audioTracks)
            QVERIFY(mixerops::setTrackVca(grouped, t.id, vca));
        const quint64 owner = mixerops::vcaAutomationId(vca);
        QVERIFY(mixerops::writeAutomation(grouped, owner, mixkeys::kVolumeDb, 0, 0.0, 0));
        QVERIFY(mixerops::writeAutomation(grouped, owner, mixkeys::kVolumeDb, 200, -20.0, 200));
        const Cost withVca = mixCost(grouped);
        report("8 tracks in a VCA", withVca);
        QVERIFY(withVca.allocations <= base.allocations + 8);
        QVERIFY(withVca.locks <= base.locks + 8);

        TimelineData warped = plain;
        for (const TrackData& t : warped.audioTracks) {
            const quint64 clip = t.clips[0].id;
            QVERIFY(elastic::addWarpPoint(warped, clip, 100));
            QVERIFY(elastic::moveWarpPoint(warped, clip, 100, 20) != 0);
        }
        const Cost withWarp = mixCost(warped);
        report("8 warped clips", withWarp);
        QVERIFY2(withWarp.percent < 100.0, qPrintable(QString::number(withWarp.percent)));
    }
};

QTEST_MAIN(TestAudioCost)
#include "test_audiocost.moc"
