// SPDX-License-Identifier: GPL-3.0-or-later
#include "render/TextAnimator.h"

#include "core/ParamKeys.h"

#include <QTextBoundaryFinder>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace kk::render {

namespace {

/// The part of the whole animation one letter, word or line takes; the rest is the stagger.
constexpr double kUnitShare = 0.4;
constexpr double kMinScale = 0.001; ///< a transform must stay invertible

TextMove moveOf(const QString& id)
{
    static const std::pair<QLatin1String, TextMove> ids[] = {
        {QLatin1String("type"), TextMove::Type}, {QLatin1String("fade"), TextMove::Fade},
        {QLatin1String("rise"), TextMove::Rise}, {QLatin1String("fall"), TextMove::Fall},
        {QLatin1String("slide"), TextMove::Slide}, {QLatin1String("pop"), TextMove::Pop},
        {QLatin1String("bounce"), TextMove::Bounce}, {QLatin1String("spin"), TextMove::Spin}};
    for (const auto& [name, move] : ids) {
        if (id == name)
            return move;
    }
    return TextMove::None;
}

double easeOut(double t)
{
    return 1.0 - std::pow(1.0 - t, 3.0);
}

/// Ends at 1 after going about 10 % too far.
double backOut(double t)
{
    constexpr double c = 1.70158;
    const double u = t - 1.0;
    return 1.0 + (c + 1.0) * u * u * u + c * u * u;
}

double bounceOut(double t)
{
    constexpr double n = 7.5625, d = 2.75;
    if (t < 1.0 / d)
        return n * t * t;
    if (t < 2.0 / d)
        return n * (t -= 1.5 / d) * t + 0.75;
    if (t < 2.5 / d)
        return n * (t -= 2.25 / d) * t + 0.9375;
    return n * (t -= 2.625 / d) * t + 0.984375;
}

/// The look of a character whose unit is @p t (0..1) of the way in; @p em is the font size.
TextPlus::CharXf transformAt(TextMove move, double t, double em)
{
    TextPlus::CharXf x;
    if (t >= 1.0)
        return x;
    if (t <= 0.0) {
        x.opacity = 0.0;
        return x;
    }
    const double left = 1.0 - easeOut(t);
    const double quickFade = std::min(1.0, t * 3.0);
    switch (move) {
    case TextMove::None:
    case TextMove::Type:
        break;
    case TextMove::Fade:
        x.opacity = t;
        break;
    case TextMove::Rise:
        x.dy = 0.7 * em * left;
        x.opacity = quickFade;
        break;
    case TextMove::Fall:
        x.dy = -0.7 * em * left;
        x.opacity = quickFade;
        break;
    case TextMove::Slide:
        x.dx = -1.2 * em * left;
        x.opacity = quickFade;
        break;
    case TextMove::Pop:
        x.size = std::max(kMinScale, backOut(t));
        x.opacity = quickFade;
        break;
    case TextMove::Bounce:
        x.dy = -1.2 * em * (1.0 - bounceOut(t));
        x.opacity = quickFade;
        break;
    case TextMove::Spin:
        x.angle = -120.0 * left;
        x.size = std::max(kMinScale, 1.0 - 0.6 * left);
        x.opacity = quickFade;
        break;
    }
    return x;
}

/// The turn (0 = first) of every unit.
std::vector<int> turns(int count, TextOrder order)
{
    std::vector<int> units(static_cast<size_t>(count));
    std::iota(units.begin(), units.end(), 0);
    switch (order) {
    case TextOrder::Forward:
        break;
    case TextOrder::Backward:
        std::reverse(units.begin(), units.end());
        break;
    case TextOrder::Centre:
        std::stable_sort(units.begin(), units.end(), [count](int a, int b) {
            return std::abs(2 * a - (count - 1)) < std::abs(2 * b - (count - 1));
        });
        break;
    case TextOrder::Random: {
        // The same shuffle on every computer and in every frame: a fixed generator.
        quint32 state = 0x9E3779B9u;
        for (int i = count - 1; i > 0; --i) {
            state = state * 1664525u + 1013904223u;
            std::swap(units[size_t(i)], units[size_t((state >> 16) % quint32(i + 1))]);
        }
        break;
    }
    }
    std::vector<int> turn(units.size());
    for (size_t i = 0; i < units.size(); ++i)
        turn[size_t(units[i])] = int(i);
    return turn;
}

} // namespace

TextAnimation textAnimation(const ParamSet& params)
{
    TextAnimation a;
    a.in = moveOf(params.staticValue(keys::AnimIn).toString());
    a.out = moveOf(params.staticValue(keys::AnimOut).toString());
    if (a.in == TextMove::None && a.out == TextMove::None)
        return a;
    a.inSeconds = std::max(0.0, params.value(keys::AnimInTime, 0));
    a.outSeconds = std::max(0.0, params.value(keys::AnimOutTime, 0));
    const QString unit = params.staticValue(keys::AnimUnit).toString();
    a.unit = unit == QLatin1String("word") ? TextUnit::Word
        : unit == QLatin1String("line")    ? TextUnit::Line
                                           : TextUnit::Letter;
    const QString order = params.staticValue(keys::AnimOrder).toString();
    a.order = order == QLatin1String("backward") ? TextOrder::Backward
        : order == QLatin1String("center")       ? TextOrder::Centre
        : order == QLatin1String("random")       ? TextOrder::Random
                                                 : TextOrder::Forward;
    return a;
}

std::vector<int> textUnits(const QString& text, TextUnit unit)
{
    std::vector<int> units;
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    int current = 0;
    bool any = false; // the current unit has a character
    bool gap = false; // white space since the last letter of the current word
    int from = 0;
    for (int to = finder.toNextBoundary(); to > 0; from = to, to = finder.toNextBoundary()) {
        const QString piece = text.mid(from, to - from);
        if (piece == QLatin1String("\n") || piece == QLatin1String("\r")
            || piece == QLatin1String("\r\n")) {
            if (any && unit != TextUnit::Letter) {
                ++current;
                any = gap = false;
            }
            continue;
        }
        const bool space = piece.trimmed().isEmpty();
        if (unit == TextUnit::Word && any && gap && !space) {
            ++current;
            gap = false;
        }
        units.push_back(current);
        any = true;
        if (space)
            gap = true;
        if (unit == TextUnit::Letter)
            ++current;
    }
    return units;
}

void applyTextAnimation(TitleStyle& style, const TextAnimation& animation, int64_t localFrame,
    int64_t duration, double fps)
{
    if ((animation.in == TextMove::None && animation.out == TextMove::None) || duration < 1
        || fps <= 0.0)
        return;
    double inFrames = animation.in == TextMove::None ? 0.0 : animation.inSeconds * fps;
    double outFrames = animation.out == TextMove::None ? 0.0 : animation.outSeconds * fps;
    const double room = double(std::max<int64_t>(1, duration - 1));
    if (inFrames + outFrames > room) {
        const double fit = room / (inFrames + outFrames);
        inFrames *= fit;
        outFrames *= fit;
    }
    const double fromStart = double(localFrame);
    const double toEnd = double(duration - 1 - localFrame);
    const bool leaving = outFrames > 0.0 && toEnd < outFrames;
    if (!leaving && !(inFrames > 0.0 && fromStart < inFrames))
        return; // at rest
    // Out is In played backwards, except that the unit that came first also goes first.
    const TextMove move = leaving ? animation.out : animation.in;
    const double at = std::clamp(
        leaving ? toEnd / outFrames : fromStart / inFrames, 0.0, 1.0);

    std::vector<int> units = textUnits(style.text, animation.unit);
    if (units.empty())
        return;
    const int count = units.back() + 1;
    const std::vector<int> turn = turns(count, animation.order);
    std::vector<TextPlus::CharXf> perUnit(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        const int t = leaving ? count - 1 - turn[size_t(i)] : turn[size_t(i)];
        double progress = 0.0;
        if (move == TextMove::Type) {
            progress = at * count >= t + 1 ? 1.0 : 0.0;
        } else {
            const double share = count == 1 ? 1.0 : kUnitShare;
            const double begin = count == 1 ? 0.0 : (1.0 - share) * t / (count - 1);
            progress = std::clamp((at - begin) / share, 0.0, 1.0);
        }
        perUnit[size_t(i)] = transformAt(move, progress, style.size);
    }
    style.plus.titleBlock = true;
    style.plus.boxOpacity = std::min(1.0, at * 3.0);
    style.plus.chars.reserve(units.size());
    for (const int unit : units)
        style.plus.chars.push_back(perUnit[size_t(unit)]);
    if (animation.unit != TextUnit::Letter)
        style.plus.groups = std::move(units);
}

} // namespace kk::render
