// SPDX-License-Identifier: GPL-3.0-or-later
// ImportTransitions implementation: one table of names and one of wipe patterns.
#include "export/ImportTransitions.h"

#include "core/EffectRegistry.h"

#include <QRegularExpression>

#include <algorithm>

namespace kk::timelinefile {

namespace {

struct Named
{
    const char* name; ///< lower case, letters and digits only
    const char* id;
};

/// The English names of the video transitions (the importers must not depend on the language of
/// the interface), then what other programs call some of them.
constexpr Named kNames[] = {
    // Dissolve
    {"crossdissolve", "cross_dissolve"}, {"diptocolor", "dip_to_color"},
    {"additivedissolve", "additive_dissolve"}, {"blurdissolve", "blur_dissolve"},
    {"nonadditivedissolve", "non_additive_dissolve"}, {"smoothcut", "smooth_cut"},
    // Iris
    {"arrowiris", "arrow_iris"}, {"crossiris", "cross_iris"}, {"diamondiris", "diamond_iris"},
    {"eyeiris", "eye_iris"}, {"hexagoniris", "hexagon_iris"}, {"ovaliris", "oval_iris"},
    {"pentagoniris", "pentagon_iris"}, {"squareiris", "square_iris"},
    {"triangleiris", "triangle_iris"},
    // Shape
    {"box", "box_shape"}, {"heart", "heart_shape"}, {"star", "star_shape"},
    {"triangleleft", "triangle_left_shape"}, {"triangleright", "triangle_right_shape"},
    // Wipe
    {"wipe", "wipe"}, {"bandwipe", "band_wipe"}, {"centerwipe", "center_wipe"},
    {"clockwipe", "clock_wipe"}, {"radialwipe", "radial_wipe"}, {"spiralwipe", "spiral_wipe"},
    {"venetianblindwipe", "venetian_blind_wipe"}, {"lumawipe", "luma_wipe"}, {"xwipe", "x_wipe"},
    // Motion
    {"push", "push"}, {"barndoor", "barn_door"}, {"slide", "slide"}, {"split", "split"},
    // Fusion
    {"brightnessflash", "brightness_flash"}, {"zoomin", "zoom_in"},
    {"zoominandout", "zoom_in_out"}, {"crashzoom", "crash_zoom"}, {"rotate", "rotate"},
    {"rotate90", "rotate_90"}, {"noisedissolve", "noise_dissolve"}, {"glitch", "glitch"},
    {"camerashake", "camera_shake_transition"}, {"circles", "circles"}, {"flip3d", "flip_3d"},
    {"slicepush", "slice_push"}, {"warp", "warp"}, {"dropwarp", "drop_warp"},
    {"tunneloflight", "tunnel_of_light"}, {"slideleft", "slide_left"},
    {"slideright", "slide_right"}, {"slideup", "slide_up"}, {"slidedown", "slide_down"},
    {"panleft", "pan_left"}, {"panright", "pan_right"}, {"panup", "pan_up"},
    {"pandown", "pan_down"}, {"fallandbounce", "fall_and_bounce"}, {"filmstrip", "film_strip"},
    {"foregroundwipe", "foreground_wipe"}, {"painton", "paint_on"},
    {"roundanddown", "round_and_down"},
    // Resolve FX
    {"lensflarewipe", "lens_flare_wipe"}, {"rippledissolve", "ripple_dissolve"},
    {"lightleak", "light_leak"}, {"dataglitch", "data_glitch"}, {"burnaway", "burn_away"},
    // Other names
    {"edgewipe", "wipe"}, {"diptocolordissolve", "dip_to_color"},
    {"fadetocolor", "dip_to_color"}, {"venetianblind", "venetian_blind_wipe"},
    {"venetianblinds", "venetian_blind_wipe"}};

/// Wipe patterns of SMPTE 258M, numbered as in the taxonomy table of W3C SMIL's transitions.
struct Pattern
{
    int code;
    const char* id;
    const char* key; ///< a setting, null = none
    const char* value;
};
constexpr Pattern kPatterns[] = {
    {1, "wipe", "direction", "right"}, {2, "wipe", "direction", "down"},
    {3, "box_shape", "mode", "upper_left"}, {4, "box_shape", "mode", "upper_right"},
    {5, "box_shape", "mode", "lower_right"}, {6, "box_shape", "mode", "lower_left"},
    {21, "barn_door", "preset", "vertical"}, {22, "barn_door", "preset", "horizontal"},
    {23, "box_shape", "mode", "top_center"}, {24, "box_shape", "mode", "right_center"},
    {25, "box_shape", "mode", "bottom_center"}, {26, "box_shape", "mode", "left_center"},
    {101, "square_iris", "preset", "flat"}, {102, "diamond_iris", nullptr, nullptr},
    {103, "triangle_iris", "preset", "up"}, {104, "triangle_iris", "preset", "right"},
    {105, "triangle_iris", "preset", "bottom"}, {106, "triangle_iris", "preset", "left"},
    {107, "arrow_iris", "preset", "up"}, {108, "arrow_iris", "preset", "right"},
    {109, "arrow_iris", "preset", "down"}, {110, "arrow_iris", "preset", "left"},
    {111, "pentagon_iris", "preset", "up"}, {112, "pentagon_iris", "preset", "down"},
    {113, "hexagon_iris", "preset", "hexagon"},
    {114, "hexagon_iris", "preset", "hexagon_vertical"}, {119, "oval_iris", "aspect", "1"},
    {120, "oval_iris", nullptr, nullptr}, {121, "oval_iris", "aspect", "0.67"},
    {122, "eye_iris", nullptr, nullptr}, {127, "star_shape", "preset", "4"},
    {128, "star_shape", "preset", "5"}, {129, "star_shape", "preset", "6"},
    {130, "heart_shape", nullptr, nullptr}, {201, "clock_wipe", "angle", "0"},
    {202, "clock_wipe", "angle", "90"}, {203, "clock_wipe", "angle", "180"},
    {204, "clock_wipe", "angle", "270"}};

QString normalized(const QString& name)
{
    QString out;
    for (const QChar c : name) {
        if (c.isLetterOrNumber())
            out += c.toLower();
    }
    return out;
}

QString idOfName(const QString& name)
{
    const QString key = normalized(name);
    for (const Named& n : kNames) {
        if (key == QLatin1String(n.name))
            return QLatin1String(n.id);
    }
    return {};
}

} // namespace

std::optional<ImportedTransition> transitionByName(const QString& name)
{
    if (const QString id = idOfName(name); !id.isEmpty())
        return ImportedTransition {id, {}};
    // "Push Left", "Barn Door - Horizontal": the last or first word is a setting.
    static const QRegularExpression separators(QStringLiteral("[\\s_\\-(),:]+"));
    QStringList words = name.toLower().split(separators, Qt::SkipEmptyParts);
    if (words.size() < 2)
        return std::nullopt;
    static const QStringList ways {QStringLiteral("left"), QStringLiteral("right"),
        QStringLiteral("up"), QStringLiteral("down"), QStringLiteral("horizontal"),
        QStringLiteral("vertical")};
    QString way;
    if (ways.contains(words.last()))
        way = words.takeLast();
    else if (ways.contains(words.first()))
        way = words.takeFirst();
    const QString id = way.isEmpty() ? QString() : idOfName(words.join(QString()));
    if (id.isEmpty())
        return std::nullopt;
    const bool axis = way == QLatin1String("horizontal") || way == QLatin1String("vertical");
    return ImportedTransition {
        id, {{axis ? QStringLiteral("preset") : QStringLiteral("direction"), way}}};
}

std::optional<ImportedTransition> transitionByWipeCode(int code)
{
    for (const Pattern& p : kPatterns) {
        if (p.code != code)
            continue;
        ImportedTransition t {QLatin1String(p.id), {}};
        if (p.key)
            t.settings.insert(QLatin1String(p.key), QString::fromLatin1(p.value));
        return t;
    }
    return std::nullopt;
}

void applyTransitionSettings(TransitionData& transition, const QVariantMap& settings)
{
    const EffectDescriptor* descriptor = EffectRegistry::instance().find(transition.type);
    if (!descriptor)
        return;
    const auto param = [descriptor](const QString& key) -> const ParamDescriptor* {
        for (const ParamDescriptor& p : descriptor->params) {
            if (p.key == key)
                return &p;
        }
        return nullptr;
    };
    for (auto it = settings.begin(); it != settings.end(); ++it) {
        QString key = it.key();
        QString text = it.value().toString().trimmed().toLower();
        // Softness is "feather" on the shapes; a direction is a preset on some irises.
        if (!param(key)) {
            if (key == QLatin1String("softness"))
                key = QStringLiteral("feather");
            else if (key == QLatin1String("feather"))
                key = QStringLiteral("softness");
            else if (key == QLatin1String("direction"))
                key = QStringLiteral("preset");
        }
        const ParamDescriptor* p = param(key);
        if (!p)
            continue;
        if (p->type == ParamType::Double || p->type == ParamType::Int) {
            bool ok = false;
            const double v = text.toDouble(&ok);
            if (ok)
                transition.params.setBase(key, std::clamp(v, p->min, p->max));
        } else if (p->type == ParamType::Bool) {
            if (text == QLatin1String("1") || text == QLatin1String("true"))
                transition.params.setStatic(key, true);
            else if (text == QLatin1String("0") || text == QLatin1String("false"))
                transition.params.setStatic(key, false);
        } else if (p->type == ParamType::Choice) {
            if (text == QLatin1String("down") && !p->choices.contains(text))
                text = QStringLiteral("bottom"); // Triangle Iris
            if (p->choices.contains(text))
                transition.params.setStatic(key, text);
        }
    }
}

} // namespace kk::timelinefile
