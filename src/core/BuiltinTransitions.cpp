// SPDX-License-Identifier: GPL-3.0-or-later
// The video transitions of the Effects library folders: Dissolve (Additive, Blur, Non-Additive,
// Smooth Cut), Iris, Shape, Wipe, Motion, and the Fusion and Resolve FX style ones. The older four
// (Cross Dissolve, Dip to Color, Wipe, Push) are registered in BuiltinEffects.cpp and only get
// their folder here. Pixel code: src/render/GlTransitions.cpp and the Gl*Transitions.cpp files next
// to it. Behaviour: docs/behavior-spec.md section 53.
#include "core/EffectBuilders.h"
#include "core/EffectRegistry.h"
#include "core/TransitionKeys.h"
#include "core/VideoEffectKeys.h"

#include <QCoreApplication>

namespace kk {

using namespace builders;
namespace k = tkeys;

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::BuiltinTransitions", text);
}

const QString kPx = QStringLiteral("px");
const QString kPercent = QStringLiteral("%");
const QString kDegrees = QStringLiteral("°");

using Params = QVector<ParamDescriptor>;

EffectDescriptor transition(const char* id, const QString& name, const char* group,
    const QString& description, Params params)
{
    EffectDescriptor d = descriptor(
        QLatin1String(id), name, EffectCategory::Transition, description, std::move(params));
    d.group = QLatin1String(group);
    return d;
}

/// Border colour, border width, feather and (unless @p reverse is false) reverse: shared by the
/// iris, shape and wipe transitions.
void appendEdgeSet(Params& params, bool reverse = true)
{
    params.append(color(k::Color, tr("Border Color"), QColor(Qt::white)));
    params.append(number(k::Border, tr("Border"), 0, 200, 0, 1, kPx));
    params.append(number(k::Feather, tr("Feather"), 0, 100, 0, 1, kPercent));
    if (reverse)
        params.append(boolean(k::Reverse, tr("Reverse"), false));
}

/// Parameters of a shape that grows from a centre: @p first, centre offset, rotation, edge set.
Params shapeParams(Params first, bool rotation)
{
    first.append(number(k::OffsetX, tr("Offset X"), -100, 100, 0, 1, kPercent));
    first.append(number(k::OffsetY, tr("Offset Y"), -100, 100, 0, 1, kPercent));
    if (rotation)
        first.append(number(k::Rotation, tr("Rotation"), -360, 360, 0, 1, kDegrees));
    appendEdgeSet(first);
    return first;
}

ParamDescriptor aspect(const QString& label, double def = 1.0)
{
    return number(k::Aspect, label, 0.2, 5, def, 0.05);
}

Params ratios()
{
    return {number(k::StartRatio, tr("Start Ratio"), 0, 100, 0, 1, kPercent),
        number(k::EndRatio, tr("End Ratio"), 0, 100, 100, 1, kPercent)};
}

/// The three dissolve parameters: Start Ratio, End Ratio, Reverse.
Params dissolveParams()
{
    return ratios() + Params {boolean(k::Reverse, tr("Reverse"), false)};
}

/// Border colour, width and feather of the Motion transitions.
Params motionEdge()
{
    return {color(k::Color, tr("Border Color"), QColor(Qt::white)),
        number(k::Border, tr("Border"), 0, 200, 0, 1, kPx),
        number(k::Feather, tr("Feather"), 0, 100, 0, 1, kPercent)};
}

ParamDescriptor presets(const QStringList& values, const QStringList& labels)
{
    return choice(k::Preset, tr("Preset"), values, labels, values.first());
}

Params withEdgeSet(Params params, bool reverse = true)
{
    appendEdgeSet(params, reverse);
    return params;
}

} // namespace

void EffectRegistry::registerTransitions()
{
    using namespace effectgroups;
    // The four older ones into their folders.
    static const struct
    {
        const char* id;
        const char* folder;
    } kFolders[] = {
        {"cross_dissolve", Dissolve}, {"dip_to_color", Dissolve}, {"wipe", Wipe}, {"push", Motion}};
    for (const auto& [id, folder] : kFolders)
        m_descriptors[m_index.value(QLatin1String(id))].group = QLatin1String(folder);

    // Parameters the first four were missing (new ones default to what they always did, so
    // saved projects load and render the same).
    const auto extend = [this](const char* id, const Params& more) {
        m_descriptors[m_index.value(QLatin1String(id))].params += more;
    };
    const auto reverse = [] { return boolean(k::Reverse, tr("Reverse"), false); };
    extend("cross_dissolve", ratios() + Params {reverse()});
    extend("dip_to_color", ratios() + Params {reverse()});
    extend("wipe",
        {color(k::Color, tr("Border Color"), QColor(Qt::white)),
            number(k::Border, tr("Border"), 0, 200, 0, 1, kPx), reverse()});
    extend("push", motionEdge());

    // ---- Dissolve ----
    add(transition("additive_dissolve", tr("Additive Dissolve"), Dissolve,
        tr("Add the two pictures: brighter in the middle, back to normal at both ends"),
        dissolveParams()));
    {
        Params params = dissolveParams();
        params.append(number(k::BlurH, tr("Horizontal Strength"), 0, 30, 4, 0.5, kPercent));
        params.append(number(k::BlurV, tr("Vertical Strength"), 0, 30, 4, 0.5, kPercent));
        add(transition("blur_dissolve", tr("Blur Dissolve"), Dissolve,
            tr("Dissolve with a blur that peaks in the middle"), params));
    }
    add(transition("non_additive_dissolve", tr("Non-Additive Dissolve"), Dissolve,
        tr("Dissolve that keeps the brighter of the two pictures"), dissolveParams()));
    add(transition("smooth_cut", tr("Smooth Cut"), Dissolve,
        tr("Hide a jump cut by morphing the pictures into each other along their motion (optical "
           "flow); use it on a short transition of 2 to 6 frames"),
        {}));

    // ---- Iris ----
    add(transition("arrow_iris", tr("Arrow Iris"), Iris, tr("An arrow grows from the centre"),
        shapeParams({presets({"up", "down", "left", "right"},
                         {tr("Up"), tr("Down"), tr("Left"), tr("Right")}),
                        aspect(tr("Aspect Ratio"))},
            true)));
    add(transition("cross_iris", tr("Cross Iris"), Iris, tr("A cross grows from the centre"),
        shapeParams({}, false)));
    add(transition("diamond_iris", tr("Diamond Iris"), Iris, tr("A diamond grows from the centre"),
        shapeParams({}, false)));
    add(transition("eye_iris", tr("Eye Iris"), Iris, tr("An eye opens from the centre"),
        shapeParams({}, false)));
    add(transition("hexagon_iris", tr("Hexagon Iris"), Iris, tr("A hexagon grows from the centre"),
        shapeParams(
            {presets({"hexagon", "hexagon_vertical"}, {tr("Hexagon"), tr("Hexagon Vertical")}),
                aspect(tr("Aspect Ratio"))},
            true)));
    add(transition("oval_iris", tr("Oval Iris"), Iris, tr("An oval grows from the centre"),
        shapeParams({aspect(tr("Oval Ratio"), 1.5)}, false)));
    add(transition("pentagon_iris", tr("Pentagon Iris"), Iris,
        tr("A pentagon grows from the centre"),
        shapeParams(
            {presets({"up", "down"}, {tr("Up"), tr("Down")}), aspect(tr("Aspect Ratio"))}, true)));
    add(transition("square_iris", tr("Square Iris"), Iris, tr("A square grows from the centre"),
        shapeParams(
            {presets({"flat", "point"}, {tr("Flat"), tr("Point")}), aspect(tr("Aspect Ratio"))},
            true)));
    add(transition("triangle_iris", tr("Triangle Iris"), Iris,
        tr("A triangle grows from the centre"),
        shapeParams({presets({"up", "bottom", "left", "right"},
                         {tr("Up"), tr("Bottom"), tr("Left"), tr("Right")}),
                        aspect(tr("Aspect Ratio"))},
            true)));

    // ---- Shape ----
    {
        const QStringList modes {"upper_left", "upper_right", "lower_left", "lower_right",
            "left_center", "top_center", "right_center", "bottom_center"};
        const QStringList labels {tr("Upper Left"), tr("Upper Right"), tr("Lower Left"),
            tr("Lower Right"), tr("Left Center"), tr("Top Center"), tr("Right Center"),
            tr("Bottom Center")};
        add(transition("box_shape", tr("Box"), Shape,
            tr("A box grows from a corner or the middle of an edge"),
            withEdgeSet({choice(k::Mode, tr("Mode"), modes, labels, modes.first())})));
    }
    add(transition("heart_shape", tr("Heart"), Shape, tr("A heart grows from the centre"),
        shapeParams({aspect(tr("Aspect Ratio"))}, true)));
    add(transition("star_shape", tr("Star"), Shape, tr("A star grows from the centre"),
        shapeParams({presets({"5", "4", "6"}, {tr("5-Point"), tr("4-Point"), tr("6-Point")}),
                        aspect(tr("Aspect Ratio"))},
            true)));
    add(transition("triangle_left_shape", tr("Triangle Left"), Shape,
        tr("A triangle grows from the right edge towards the left"), withEdgeSet({})));
    add(transition("triangle_right_shape", tr("Triangle Right"), Shape,
        tr("A triangle grows from the left edge towards the right"), withEdgeSet({})));

    // ---- Wipe ----
    add(transition("band_wipe", tr("Band Wipe"), Wipe, tr("Strips slide in from alternate sides"),
        withEdgeSet({presets({"horizontal", "vertical", "horizontal_bilinear", "vertical_bilinear"},
                         {tr("Horizontal"), tr("Vertical"), tr("Horizontal Bilinear"),
                             tr("Vertical Bilinear")}),
            number(k::Repeat, tr("Bands"), 2, 50, 8, 1)})));
    add(transition("center_wipe", tr("Center Wipe"), Wipe,
        tr("The next clip opens from a line through the centre"),
        withEdgeSet({number(k::Angle, tr("Angle"), -360, 360, 0, 1, kDegrees)})));
    add(transition("clock_wipe", tr("Clock Wipe"), Wipe,
        tr("A hand sweeps round the centre like a clock"),
        withEdgeSet({number(k::Angle, tr("Angle"), -360, 360, 0, 1, kDegrees),
                        boolean(k::Clockwise, tr("Clockwise"), true)},
            false)));
    add(transition("radial_wipe", tr("Radial Wipe"), Wipe,
        tr("A hand sweeps half a turn round the bottom centre"), withEdgeSet({})));
    add(transition("spiral_wipe", tr("Spiral Wipe"), Wipe,
        tr("The next clip spirals out from the centre"), withEdgeSet({})));
    add(transition("venetian_blind_wipe", tr("Venetian Blind Wipe"), Wipe,
        tr("Slats open one after another"),
        withEdgeSet({number(k::Repeat, tr("Repeat"), 1, 50, 8, 1),
            number(k::Angle, tr("Angle"), -360, 360, 90, 1, kDegrees)})));
    // Luma Wipe (issue 44, like Kdenlive's Wipe / MLT "luma"): a grayscale picture decides the
    // order the pixels switch. Behaviour and pixel code: src/render/LumaWipe.h.
    {
        ParamDescriptor softness = number(k::Softness, tr("Softness"), 0, 100, 20, 1, kPercent);
        softness.animatable = false;
        add(transition("luma_wipe", tr("Luma Wipe"), Wipe,
            tr("A grayscale picture decides the order in which the next clip appears: dark parts "
               "first"),
            {choice(QStringLiteral("lumaPattern"), tr("Pattern"),
                 {"radial", "clock", "diamond", "bars", "noise", "image"},
                 {tr("Radial"), tr("Clock"), tr("Diamond"), tr("Bars"), tr("Noise"),
                     tr("Image File")},
                 QStringLiteral("radial")),
                file(QStringLiteral("lumaImage"), tr("Image"),
                    tr("Pictures (*.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp *.svg);;All files (*)")),
                softness, boolean(k::Invert, tr("Invert"), false)}));
    }
    add(transition("x_wipe", tr("X Wipe"), Wipe, tr("The next clip opens along the two diagonals"),
        withEdgeSet({})));

    // ---- Motion ----
    const QStringList dirs {"left", "right", "up", "down"};
    const QStringList dirLabels {tr("Left"), tr("Right"), tr("Up"), tr("Down")};
    const ParamDescriptor blur = number(k::MotionBlur, tr("Motion Blur"), 0, 100, 0, 1, kPercent);
    add(transition("barn_door", tr("Barn Door"), Motion,
        tr("The picture opens like a barn door from the centre"),
        Params {presets({"vertical", "horizontal"}, {tr("Vertical"), tr("Horizontal")}),
            boolean(k::Reverse, tr("Reverse"), false), blur}
            + motionEdge()));
    add(transition("slide", tr("Slide"), Motion, tr("One clip slides over or off the other"),
        Params {choice(k::Direction, tr("Direction"), dirs, dirLabels, QStringLiteral("left")),
            choice(k::Mode, tr("Mode"), {"in", "out"}, {tr("Slide In"), tr("Slide Out")},
                QStringLiteral("in")),
            blur}
            + motionEdge()));
    add(transition("split", tr("Split"), Motion,
        tr("The picture splits and the halves move apart in opposite directions"),
        Params {presets({"horizontal", "vertical"}, {tr("Horizontal"), tr("Vertical")}),
            boolean(k::Reverse, tr("Reverse"), false), blur}
            + motionEdge()));

    // ---- Fusion Transitions: designed from the one-line descriptions of such transitions ----
    const auto centre = [] {
        return Params {number(k::OffsetX, tr("Offset X"), -100, 100, 0, 1, kPercent),
            number(k::OffsetY, tr("Offset Y"), -100, 100, 0, 1, kPercent)};
    };
    const auto strength
        = [](double def) { return number(k::Strength, tr("Strength"), 0, 100, def, 1, kPercent); };
    add(transition("brightness_flash", tr("Brightness Flash"), FusionTransitions,
        tr("A flash of light covers the cut"),
        {number(k::Brightness, tr("Brightness"), 0, 300, 100, 1, kPercent)}));
    const auto zoomParams = [&](double def) {
        return Params {number(k::Zoom, tr("Zoom Scale"), 10, 500, def, 1, kPercent)} + centre();
    };
    add(transition("zoom_in", tr("Zoom In"), FusionTransitions,
        tr("The first clip zooms in while the next one zooms into place"), zoomParams(100)));
    add(transition("zoom_in_out", tr("Zoom In and Out"), FusionTransitions,
        tr("Zoom in on the first clip, zoom out to the next one"), zoomParams(100)));
    add(transition("crash_zoom", tr("Crash Zoom"), FusionTransitions,
        tr("A fast zoom into the first clip, a fast zoom out of the next one"), zoomParams(150)));
    add(transition(
        "rotate", tr("Rotate"), FusionTransitions, tr("Half a turn while dissolving"), {}));
    add(transition("rotate_90", tr("Rotate 90"), FusionTransitions,
        tr("A quarter turn while dissolving"), {}));
    add(transition("noise_dissolve", tr("Noise Dissolve"), FusionTransitions,
        tr("Dissolve through a noise pattern"),
        {number(k::Size, tr("Grain Size"), 2, 400, 40, 1, kPx),
            number(k::Softness, tr("Softness"), 0, 100, 20, 1, kPercent)}));
    add(transition("glitch", tr("Glitch"), FusionTransitions,
        tr("The picture breaks up in strips and colour channels"), {strength(50)}));
    add(transition("camera_shake_transition", tr("Camera Shake"), FusionTransitions,
        tr("Shaking pictures with split colour channels"),
        {number(k::Speed, tr("Shake Speed"), 1, 50, 12, 1), strength(30)}));
    add(transition("circles", tr("Circles"), FusionTransitions,
        tr("Rings open one after another and show the next clip"),
        Params {number(k::Count, tr("Rings"), 1, 50, 8, 1)} + centre()));
    add(transition("flip_3d", tr("Flip 3D"), FusionTransitions,
        tr("The picture turns round like a card"), {}));
    add(transition("slice_push", tr("Slice Push"), FusionTransitions,
        tr("Strips slide out one after another and push the next clip in"),
        {number(k::Count, tr("Slices"), 2, 40, 6, 1)}));
    add(transition("warp", tr("Warp"), FusionTransitions,
        tr("A swirl draws the picture into the next one"), Params {strength(50)} + centre()));
    add(transition("drop_warp", tr("Drop Warp"), FusionTransitions,
        tr("A ripple spreads from a drop and brings in the next clip"),
        Params {strength(50)} + centre()));
    add(transition("tunnel_of_light", tr("Tunnel of Light"), FusionTransitions,
        tr("The first clip is sucked into a glowing point, the next one grows out of it"),
        Params {number(k::Glow, tr("Glow Gain"), 0, 300, 100, 1, kPercent),
            number(k::Size, tr("Glow Size"), 1, 100, 20, 1, kPercent)}
            + centre()));

    // ---- Shader FX transitions (issue 51, spec 271) ----
    add(transition("lens_flare_wipe", tr("Lens Flare Wipe"), ResolveFxTransitions,
        tr("A lens flare runs across the frame and uncovers the next clip behind it"),
        {number(k::Angle, tr("Angle"), -360, 360, 0, 1, kDegrees),
            number(k::Strength, tr("Flare Brightness"), 0, 300, 100, 1, kPercent),
            number(k::Size, tr("Flare Size"), 10, 300, 100, 1, kPercent),
            number(k::Softness, tr("Softness"), 0, 100, 20, 1, kPercent),
            number(k::OffsetY, tr("Flare Offset"), -50, 50, 0, 1, kPercent),
            color(k::Color, tr("Flare Color"), QColor(255, 220, 170))}));
    add(transition("ripple_dissolve", tr("Ripple Dissolve"), ResolveFxTransitions,
        tr("The next clip spreads from a point as ripples that bend both pictures"),
        Params {number(k::Strength, tr("Ripple Strength"), 0, 100, 60, 1, kPercent),
            number(k::Count, tr("Ripples"), 1, 30, 6, 1),
            number(k::Softness, tr("Softness"), 0, 100, 40, 1, kPercent)}
            + centre()));
    add(transition("light_leak", tr("Light Leak"), ResolveFxTransitions,
        tr("Warm light leaks in over the cut and fades away, like film struck by daylight"),
        {number(k::Angle, tr("Angle"), -360, 360, 20, 1, kDegrees),
            number(k::Strength, tr("Intensity"), 0, 200, 100, 1, kPercent),
            number(k::Size, tr("Scale"), 10, 400, 100, 1, kPercent),
            color(k::Color, tr("Leak Color"), QColor(255, 140, 50))}));
    add(transition("data_glitch", tr("Data Glitch"), ResolveFxTransitions,
        tr("Strips and blocks of the picture jump and split into colors while the clips swap"),
        {strength(70), number(k::Count, tr("Strips"), 4, 80, 18, 1)}));

    // The rest of the Fusion folder: slides, pans and the shape / motion ones.
    const auto curveParams = [] {
        return Params {choice(k::Curve, tr("Curve"), {"linear", "easing", "custom"},
                           {tr("Linear"), tr("Easing"), tr("Custom")}, QStringLiteral("linear")),
            number(k::Power, tr("Custom Curve"), 0.2, 5, 2, 0.1)};
    };
    const struct
    {
        const char* id;
        const char* name;
        const char* panName;
        const char* panId;
        const char* slideName;
    } kWays[] = {{"slide_left", QT_TRANSLATE_NOOP("kk::BuiltinTransitions", "Slide Left"),
                     QT_TRANSLATE_NOOP("kk::BuiltinTransitions", "Pan Left"), "pan_left", "left"},
        {"slide_right", QT_TRANSLATE_NOOP("kk::BuiltinTransitions", "Slide Right"),
            QT_TRANSLATE_NOOP("kk::BuiltinTransitions", "Pan Right"), "pan_right", "right"},
        {"slide_up", QT_TRANSLATE_NOOP("kk::BuiltinTransitions", "Slide Up"),
            QT_TRANSLATE_NOOP("kk::BuiltinTransitions", "Pan Up"), "pan_up", "up"},
        {"slide_down", QT_TRANSLATE_NOOP("kk::BuiltinTransitions", "Slide Down"),
            QT_TRANSLATE_NOOP("kk::BuiltinTransitions", "Pan Down"), "pan_down", "down"}};
    for (const auto& way : kWays) {
        const QString dir = QLatin1String(way.slideName);
        add(transition(way.id, tr(way.name), FusionTransitions,
            tr("The next clip slides in over the current one, moving %1").arg(dir), curveParams()));
        add(transition(way.panId, tr(way.panName), FusionTransitions,
            tr("Both pictures pan %1 with a motion blur").arg(dir),
            Params {number(k::MotionBlur, tr("Motion Blur"), 0, 100, 50, 1, kPercent)}
                + curveParams()));
    }
    // Built on the Compositing page (spec 128): the graph is TransitionData::composition; it has no
    // parameters of its own.
    add(transition("fusion_composition", tr("Fusion Composition"), FusionTransitions,
        tr("A transition you build as a node graph on the Compositing page, from the outgoing "
           "clip (MediaIn1) and the incoming clip (MediaIn2)"),
        {}));
    add(transition("fall_and_bounce", tr("Fall and Bounce"), FusionTransitions,
        tr("The next clip falls in over the current one and bounces to rest"),
        {number(k::Angle, tr("Fall Angle"), -360, 360, 90, 1, kDegrees)}));
    add(transition("film_strip", tr("Film Strip"), FusionTransitions,
        tr("The picture zooms out to a frame of a moving film strip and zooms back in on the "
           "next one"),
        Params {color(k::Color, tr("Film Color"), QColor(28, 28, 32)),
            number(k::Zoom, tr("Frame Size"), 10, 100, 55, 1, kPercent)}
            + curveParams()));
    add(transition("foreground_wipe", tr("Foreground Wipe"), FusionTransitions,
        tr("A magnifying column sweeps across and leaves the next clip behind it"),
        {boolean(k::Invert, tr("Invert Wipe"), false),
            number(k::Softness, tr("Shadow Softness"), 0, 100, 50, 1, kPercent),
            number(k::Border, tr("Border Width"), 0, 200, 4, 1, kPx),
            color(k::Color, tr("Border Color"), QColor(Qt::white))}));
    add(transition("paint_on", tr("Paint On"), FusionTransitions,
        tr("Brush strokes paint the next clip over the current one"),
        {number(k::Count, tr("Strokes"), 2, 40, 8, 1),
            number(k::Shadow, tr("Shadow Blend"), 0, 100, 50, 1, kPercent)}));
    add(transition("round_and_down", tr("Round and Down"), FusionTransitions,
        tr("The current clip swings down round a pivot while it fades into the next"),
        Params {number(k::Angle, tr("Angle"), -360, 360, 90, 1, kDegrees),
            number(k::OffsetX, tr("Pivot X"), -100, 100, -50, 1, kPercent),
            number(k::OffsetY, tr("Pivot Y"), -100, 100, 0, 1, kPercent)}
            + curveParams()));

    // ---- Resolve FX Transitions ----
    add(transition("burn_away", tr("Burn Away"), ResolveFxTransitions,
        tr("The first clip burns away from one side and shows the next one"),
        {number(k::Angle, tr("Angle"), -360, 360, 0, 1, kDegrees),
            number(k::Raggedness, tr("Raggedness"), 0, 100, 50, 1, kPercent),
            number(k::Glow, tr("Glow Brightness"), 0, 300, 100, 1, kPercent),
            number(k::Char, tr("Char"), 0, 100, 40, 1, kPercent)}));
    {
        Params params;
        params << file(fxkeys::DctlFile, tr("DCTL File"), QStringLiteral("DCTL (*.dctl)"));
        for (int i = 1; i <= 8; ++i)
            params << number(fxkeys::dctlParam(i), tr("Parameter %1 (from default)").arg(i),
                -1000, 1000, 0, 0.01);
        for (int i = 1; i <= 2; ++i)
            params << color(fxkeys::dctlColor(i), tr("Color Parameter %1").arg(i),
                QColor(255, 255, 255));
        add(transition(fxid::DctlTransition, tr("DCTL Transition"), ResolveFxTransitions,
            tr("Runs a DaVinci CTL file (.dctl) with a transition() function between the two "
               "clips. The sliders of the file are the parameters below, each as a change from "
               "the default set in the file"),
            params));
    }
}

} // namespace kk
