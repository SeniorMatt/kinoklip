// SPDX-License-Identifier: GPL-3.0-or-later
// MixerJson — (de)serialization of channel strips, track mixer settings and buses.
#include "core/MixerJson.h"

#include "core/MixerOps.h"
#include "core/Serialization.h"
#include "core/TimelineData.h"

#include <QJsonArray>

#include <algorithm>

namespace kk::serialization {

namespace {

/// The project file's name of a main bus format other than stereo.
const char* formatKey(BusFormat format)
{
    return format == BusFormat::Mono ? "mono" : format == BusFormat::Surround71 ? "7.1" : "5.1";
}

QLatin1String key(const char* name)
{
    return QLatin1String(name);
}

/// Writes @p value under @p name when it differs from @p def.
void putIf(QJsonObject& o, const char* name, double value, double def)
{
    if (value != def)
        o[key(name)] = value;
}

void putIf(QJsonObject& o, const char* name, bool value, bool def)
{
    if (value != def)
        o[key(name)] = value;
}

QJsonObject bandToJson(const EqBand& b)
{
    return QJsonObject {{key("type"), eqBandTypeToString(b.type)}, {key("on"), b.enabled},
        {key("freq"), b.frequencyHz}, {key("gain"), b.gainDb}, {key("q"), b.q}};
}

EqBand bandFromJson(const QJsonObject& o, const EqBand& def)
{
    EqBand b;
    b.type = eqBandTypeFromString(o.value(key("type")).toString(), def.type);
    b.enabled = o.value(key("on")).toBool(def.enabled);
    b.frequencyHz = o.value(key("freq")).toDouble(def.frequencyHz);
    b.gainDb = o.value(key("gain")).toDouble(def.gainDb);
    b.q = o.value(key("q")).toDouble(def.q);
    return b;
}

} // namespace

QJsonObject eqToJson(const EqSettings& settings)
{
    QJsonObject eq;
    eq[key("on")] = settings.enabled;
    QJsonArray bands;
    for (const EqBand& b : settings.bands)
        bands.append(bandToJson(b));
    eq[key("bands")] = bands;
    return eq;
}

EqSettings eqFromJson(const QJsonObject& eq)
{
    EqSettings s;
    s.enabled = eq.value(key("on")).toBool(false);
    const QJsonArray bands = eq.value(key("bands")).toArray();
    for (int i = 0; i < kEqBandCount && i < bands.size(); ++i)
        s.bands[size_t(i)] = bandFromJson(bands.at(i).toObject(), s.bands[size_t(i)]);
    return s;
}

QJsonObject stripToJson(const ChannelStrip& s)
{
    const ChannelStrip def;
    QJsonObject o;
    if (s.eq != def.eq)
        o[key("eq")] = eqToJson(s.eq);
    putIf(o, "invertL", s.invertLeft, def.invertLeft);
    putIf(o, "invertR", s.invertRight, def.invertRight);
    if (!s.sends.isEmpty()) {
        QJsonArray sends;
        for (const SendData& d : s.sends) {
            QJsonObject so {{key("bus"), d.busId}, {key("level"), d.levelDb}};
            putIf(so, "on", d.enabled, true);
            putIf(so, "pre", d.preFader, false);
            putIf(so, "pan", d.pan, 0.0);
            sends.append(so);
        }
        o[key("sends")] = sends;
    }
    if (s.dynamics != def.dynamics) {
        const DynamicsSettings& d = s.dynamics;
        const DynamicsSettings dd;
        QJsonObject dyn;
        putIf(dyn, "gate", d.gateEnabled, dd.gateEnabled);
        if (d.gateMode != dd.gateMode)
            dyn[key("gateMode")] = QStringLiteral("expander");
        putIf(dyn, "gateThreshold", d.gateThresholdDb, dd.gateThresholdDb);
        putIf(dyn, "gateRange", d.gateRangeDb, dd.gateRangeDb);
        putIf(dyn, "gateRatio", d.gateRatio, dd.gateRatio);
        putIf(dyn, "gateAttack", d.gateAttackMs, dd.gateAttackMs);
        putIf(dyn, "gateHold", d.gateHoldMs, dd.gateHoldMs);
        putIf(dyn, "gateRelease", d.gateReleaseMs, dd.gateReleaseMs);
        putIf(dyn, "gateHysteresis", d.gateHysteresisDb, dd.gateHysteresisDb);
        if (d.keyKind != dd.keyKind) {
            dyn[key("keyKind")] = d.keyKind == KeyKind::Track ? QStringLiteral("track")
                                                              : QStringLiteral("bus");
            dyn[key("keyId")] = QString::number(d.keyId);
        }
        putIf(dyn, "keyLowCut", d.keyLowCutHz, dd.keyLowCutHz);
        putIf(dyn, "keyHighCut", d.keyHighCutHz, dd.keyHighCutHz);
        putIf(dyn, "compressor", d.compressorEnabled, dd.compressorEnabled);
        putIf(dyn, "threshold", d.thresholdDb, dd.thresholdDb);
        putIf(dyn, "ratio", d.ratio, dd.ratio);
        putIf(dyn, "attack", d.attackMs, dd.attackMs);
        putIf(dyn, "release", d.releaseMs, dd.releaseMs);
        putIf(dyn, "makeup", d.makeupDb, dd.makeupDb);
        putIf(dyn, "knee", d.kneeDb, dd.kneeDb);
        putIf(dyn, "limiter", d.limiterEnabled, dd.limiterEnabled);
        putIf(dyn, "ceiling", d.limiterCeilingDb, dd.limiterCeilingDb);
        putIf(dyn, "limiterRelease", d.limiterReleaseMs, dd.limiterReleaseMs);
        o[key("dynamics")] = dyn;
    }
    putIf(o, "volume", s.volumeDb, def.volumeDb);
    putIf(o, "pan", s.pan, def.pan);
    putIf(o, "muted", s.muted, def.muted);
    return o;
}

ChannelStrip stripFromJson(const QJsonObject& o)
{
    ChannelStrip s;
    if (o.contains(key("eq")))
        s.eq = eqFromJson(o.value(key("eq")).toObject());
    s.invertLeft = o.value(key("invertL")).toBool(false);
    s.invertRight = o.value(key("invertR")).toBool(false);
    for (const QJsonValue& v : o.value(key("sends")).toArray()) {
        const QJsonObject so = v.toObject();
        SendData d;
        d.busId = so.value(key("bus")).toInt(0);
        if (d.busId <= 0 || s.sends.size() >= kMaxSends)
            continue;
        const bool duplicate = std::any_of(s.sends.begin(), s.sends.end(),
            [&](const SendData& e) { return e.busId == d.busId; });
        if (duplicate)
            continue;
        d.levelDb = so.value(key("level")).toDouble(0.0);
        d.enabled = so.value(key("on")).toBool(true);
        d.preFader = so.value(key("pre")).toBool(false);
        d.pan = so.value(key("pan")).toDouble(0.0);
        s.sends.append(d);
    }
    if (o.contains(key("dynamics"))) {
        const QJsonObject dyn = o.value(key("dynamics")).toObject();
        DynamicsSettings& d = s.dynamics;
        d.gateEnabled = dyn.value(key("gate")).toBool(d.gateEnabled);
        d.gateMode = dyn.value(key("gateMode")).toString() == QLatin1String("expander")
            ? GateMode::Expander
            : GateMode::Gate;
        d.gateThresholdDb = dyn.value(key("gateThreshold")).toDouble(d.gateThresholdDb);
        d.gateRangeDb = dyn.value(key("gateRange")).toDouble(d.gateRangeDb);
        d.gateRatio = dyn.value(key("gateRatio")).toDouble(d.gateRatio);
        d.gateAttackMs = dyn.value(key("gateAttack")).toDouble(d.gateAttackMs);
        d.gateHoldMs = dyn.value(key("gateHold")).toDouble(d.gateHoldMs);
        d.gateReleaseMs = dyn.value(key("gateRelease")).toDouble(d.gateReleaseMs);
        d.gateHysteresisDb = dyn.value(key("gateHysteresis")).toDouble(d.gateHysteresisDb);
        {
            const QString kind = dyn.value(key("keyKind")).toString();
            d.keyKind = kind == QLatin1String("track") ? KeyKind::Track
                : kind == QLatin1String("bus")         ? KeyKind::Bus
                                                       : KeyKind::Self;
            d.keyId = d.keyKind == KeyKind::Self ? 0 : dyn.value(key("keyId")).toString().toULongLong();
        }
        d.keyLowCutHz = dyn.value(key("keyLowCut")).toDouble(d.keyLowCutHz);
        d.keyHighCutHz = dyn.value(key("keyHighCut")).toDouble(d.keyHighCutHz);
        d.compressorEnabled = dyn.value(key("compressor")).toBool(d.compressorEnabled);
        d.thresholdDb = dyn.value(key("threshold")).toDouble(d.thresholdDb);
        d.ratio = dyn.value(key("ratio")).toDouble(d.ratio);
        d.attackMs = dyn.value(key("attack")).toDouble(d.attackMs);
        d.releaseMs = dyn.value(key("release")).toDouble(d.releaseMs);
        d.makeupDb = dyn.value(key("makeup")).toDouble(d.makeupDb);
        d.kneeDb = dyn.value(key("knee")).toDouble(d.kneeDb);
        d.limiterEnabled = dyn.value(key("limiter")).toBool(d.limiterEnabled);
        d.limiterCeilingDb = dyn.value(key("ceiling")).toDouble(d.limiterCeilingDb);
        d.limiterReleaseMs = dyn.value(key("limiterRelease")).toDouble(d.limiterReleaseMs);
    }
    s.volumeDb = o.value(key("volume")).toDouble(s.volumeDb);
    s.pan = o.value(key("pan")).toDouble(s.pan);
    s.muted = o.value(key("muted")).toBool(s.muted);
    mixerops::clampStrip(s);
    return s;
}

QJsonObject trackMixToJson(const TrackMix& mix)
{
    const TrackMix def;
    QJsonObject o;
    if (mix.strip != def.strip)
        o[key("strip")] = stripToJson(mix.strip);
    putIf(o, "mono", mix.mono, def.mono);
    if (mix.vca != 0)
        o[key("vca")] = mix.vca;
    if (mix.surround != def.surround)
        o[key("surround")] = QJsonObject {{key("x"), mix.surround.x}, {key("y"), mix.surround.y},
            {key("lfe"), mix.surround.lfe}};
    if (mix.buses != def.buses) {
        QJsonArray buses;
        for (int id : mix.buses)
            buses.append(id);
        o[key("buses")] = buses;
    }
    if (mix.automation != def.automation)
        o[key("automation")] = automationModeToString(mix.automation);
    if (!mix.effects.isEmpty()) {
        QJsonArray effects;
        for (const EffectInstance& fx : mix.effects) {
            effects.append(QJsonObject {{key("id"), qint64(fx.id)}, {key("type"), fx.type},
                {key("enabled"), fx.enabled}, {key("params"), paramSetToJson(fx.params)}});
        }
        o[key("effects")] = effects;
    }
    if (mix.automationKeys != ParamSet {})
        o[key("automationKeys")] = paramSetToJson(mix.automationKeys);
    return o;
}

TrackMix trackMixFromJson(const QJsonObject& o)
{
    TrackMix mix;
    mix.strip = stripFromJson(o.value(key("strip")).toObject());
    mix.mono = o.value(key("mono")).toBool(false);
    mix.vca = std::max(0, o.value(key("vca")).toInt(0));
    if (o.contains(key("surround"))) {
        const QJsonObject so = o.value(key("surround")).toObject();
        mix.surround.x = std::clamp(so.value(key("x")).toDouble(0.0), -1.0, 1.0);
        mix.surround.y = std::clamp(so.value(key("y")).toDouble(1.0), -1.0, 1.0);
        mix.surround.lfe = std::clamp(so.value(key("lfe")).toDouble(0.0), 0.0, 1.0);
    }
    if (o.contains(key("buses"))) {
        mix.buses.clear();
        for (const QJsonValue& v : o.value(key("buses")).toArray()) {
            const int id = v.toInt(0);
            if (id > 0 && !mix.buses.contains(id))
                mix.buses.append(id);
        }
        std::sort(mix.buses.begin(), mix.buses.end());
    }
    mix.automation
        = automationModeFromString(o.value(key("automation")).toString(), mix.automation);
    for (const QJsonValue& v : o.value(key("effects")).toArray()) {
        const QJsonObject fo = v.toObject();
        EffectInstance fx;
        fx.id = quint64(fo.value(key("id")).toInteger());
        fx.type = fo.value(key("type")).toString();
        fx.enabled = fo.value(key("enabled")).toBool(true);
        fx.params = paramSetFromJson(fo.value(key("params")).toObject());
        mix.effects.append(fx);
    }
    mix.automationKeys = paramSetFromJson(o.value(key("automationKeys")).toObject());
    return mix;
}

QJsonObject mixerToJson(const MixerData& mixer)
{
    if (mixer == MixerData {})
        return {};
    QJsonObject o;
    QJsonArray buses;
    for (const BusData& b : mixer.buses) {
        QJsonObject bo {{key("id"), b.id}};
        if (!b.name.isEmpty())
            bo[key("name")] = b.name;
        putIf(bo, "mono", b.mono, false);
        putIf(bo, "aux", b.aux, false);
        if (b.strip != ChannelStrip {})
            bo[key("strip")] = stripToJson(b.strip);
        buses.append(bo);
    }
    o[key("buses")] = buses;
    o[key("output")] = mixer.outputBus;
    if (mixer.format != BusFormat::Stereo)
        o[key("format")] = QString(QLatin1String(formatKey(mixer.format)));
    o[key("nextBusId")] = mixer.nextBusId;
    // VCA groups: optional keys (an older build ignores them and plays without the group gains).
    if (!mixer.vcas.empty() || mixer.nextVcaId != 1) {
        QJsonArray vcas;
        for (const VcaData& v : mixer.vcas) {
            QJsonObject vo {{key("id"), v.id}, {key("mix"), trackMixToJson(v.mix)}};
            if (!v.name.isEmpty())
                vo[key("name")] = v.name;
            putIf(vo, "muted", v.muted, false);
            putIf(vo, "solo", v.solo, false);
            vcas.append(vo);
        }
        o[key("vcas")] = vcas;
        o[key("nextVcaId")] = mixer.nextVcaId;
    }
    return o;
}

MixerData mixerFromJson(const QJsonObject& o)
{
    MixerData mixer;
    if (o.isEmpty())
        return mixer;
    mixer.buses.clear();
    for (const QJsonValue& v : o.value(key("buses")).toArray()) {
        const QJsonObject bo = v.toObject();
        BusData b;
        b.id = bo.value(key("id")).toInt(0);
        if (b.id <= 0 || mixerops::busIndex(mixer, b.id) >= 0)
            continue; // invalid or duplicate
        b.name = bo.value(key("name")).toString();
        b.mono = bo.value(key("mono")).toBool(false);
        b.aux = bo.value(key("aux")).toBool(false) && b.id != kMainBusId;
        b.strip = stripFromJson(bo.value(key("strip")).toObject());
        mixer.buses.push_back(b);
    }
    if (mixerops::busIndex(mixer, kMainBusId) < 0)
        mixer.buses.insert(mixer.buses.begin(), BusData {});
    // The main bus first, the others in their stored order.
    std::stable_partition(mixer.buses.begin(), mixer.buses.end(),
        [](const BusData& b) { return b.id == kMainBusId; });
    mixer.format = BusFormat::Stereo;
    const QString format = o.value(key("format")).toString();
    for (const BusFormat f : {BusFormat::Mono, BusFormat::Surround51, BusFormat::Surround71}) {
        if (format == QLatin1String(formatKey(f)))
            mixer.format = f;
    }
    mixer.outputBus = o.value(key("output")).toInt(kMainBusId);
    if (mixerops::busIndex(mixer, mixer.outputBus) < 0)
        mixer.outputBus = kMainBusId;
    int maxId = kMainBusId;
    for (const BusData& b : mixer.buses)
        maxId = std::max(maxId, b.id);
    mixer.nextBusId = std::max(o.value(key("nextBusId")).toInt(maxId + 1), maxId + 1);
    for (const QJsonValue& v : o.value(key("vcas")).toArray()) {
        const QJsonObject vo = v.toObject();
        VcaData vca;
        vca.id = vo.value(key("id")).toInt(0);
        if (vca.id <= 0 || std::any_of(mixer.vcas.begin(), mixer.vcas.end(),
                [&](const VcaData& other) { return other.id == vca.id; }))
            continue;
        vca.name = vo.value(key("name")).toString();
        vca.muted = vo.value(key("muted")).toBool(false);
        vca.solo = vo.value(key("solo")).toBool(false);
        vca.mix = trackMixFromJson(vo.value(key("mix")).toObject());
        mixer.vcas.push_back(vca);
        mixer.nextVcaId = std::max(mixer.nextVcaId, vca.id + 1);
    }
    mixer.nextVcaId = std::max(o.value(key("nextVcaId")).toInt(mixer.nextVcaId), mixer.nextVcaId);
    // Bus sends only go to buses that exist, and never to the bus itself.
    for (BusData& b : mixer.buses) {
        b.strip.sends.erase(std::remove_if(b.strip.sends.begin(), b.strip.sends.end(),
                                [&](const SendData& d) {
                                    return d.busId == b.id || mixerops::busIndex(mixer, d.busId) < 0;
                                }),
            b.strip.sends.end());
    }
    return mixer;
}

void repairRoutes(const MixerData& mixer, std::vector<TrackData>& tracks)
{
    auto dropSends = [&mixer](ChannelStrip& strip) {
        strip.sends.erase(std::remove_if(strip.sends.begin(), strip.sends.end(),
                              [&mixer](const SendData& d) {
                                  return mixerops::busIndex(mixer, d.busId) < 0;
                              }),
            strip.sends.end());
    };
    for (TrackData& t : tracks) {
        // Tracks cannot be routed to an aux bus (send-only input).
        t.mix.buses.erase(std::remove_if(t.mix.buses.begin(), t.mix.buses.end(),
                              [&mixer](int id) {
                                  const int i = mixerops::busIndex(mixer, id);
                                  return i < 0 || mixer.buses[size_t(i)].aux;
                              }),
            t.mix.buses.end());
        dropSends(t.mix.strip);
        if (std::none_of(mixer.vcas.begin(), mixer.vcas.end(),
                [&](const VcaData& v) { return v.id == t.mix.vca; }))
            t.mix.vca = 0;
    }
}

} // namespace kk::serialization
