// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/GradeMotion.h"

#include "core/EffectRegistry.h"
#include "core/VideoEffectKeys.h"

namespace kk::grademotion {

QVector<EffectInstance> effectsOf(
    const MotionEffects& m, const std::function<quint64()>& allocateId)
{
    namespace k = fxkeys;
    QVector<EffectInstance> out;
    const EffectRegistry& registry = EffectRegistry::instance();
    if (m.temporalFrames > 0 && m.temporalThreshold > 0.0) {
        EffectInstance e
            = registry.createEffect(QLatin1String(fxid::TemporalNoiseReduction), allocateId());
        e.params.setBase(k::Length, double(std::clamp(m.temporalFrames, 1, 2)));
        e.params.setBase(k::Threshold, m.temporalThreshold);
        e.params.setStatic(k::NrMode, m.temporalBetter ? fxchoice::NrBetter : fxchoice::NrFaster);
        out << e;
    }
    if (m.spatialThreshold > 0.0) {
        for (int pass = 0; pass < (m.spatialBetter ? 2 : 1); ++pass) {
            EffectInstance e
                = registry.createEffect(QLatin1String(fxid::NoiseReduction), allocateId());
            e.params.setBase(k::Strength, m.spatialThreshold);
            e.params.setBase(k::Radius, m.spatialRadius);
            out << e;
        }
    }
    if (m.blurShutter > 0.0) {
        EffectInstance e
            = registry.createEffect(QLatin1String(fxid::TemporalMotionBlur), allocateId());
        e.params.setBase(k::ShutterAngle, m.blurShutter);
        out << e;
    }
    return out;
}

bool anyMotion(const TimelineData& data)
{
    for (const auto* tracks : {&data.videoTracks})
        for (const TrackData& t : *tracks)
            for (const ClipData& c : t.clips)
                if (!c.grade.motion.isDefault())
                    return true;
    return false;
}

void addMotionEffects(TimelineData& data)
{
    for (TrackData& t : data.videoTracks) {
        for (ClipData& c : t.clips) {
            if (c.grade.motion.isDefault())
                continue;
            QVector<EffectInstance> stack = effectsOf(c.grade.motion, [&] { return data.allocateId(); });
            stack += c.effects;
            c.effects = stack;
        }
    }
}

} // namespace kk::grademotion
