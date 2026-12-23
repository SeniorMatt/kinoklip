// SPDX-License-Identifier: GPL-3.0-or-later
// CaptionRenderer — caption style resolution and placement (shared by GPU and CPU paths).
#include "render/CaptionRenderer.h"

#include "core/CaptionAnimation.h"
#include "core/ParamKeys.h"
#include "core/Subtitles.h"
#include "render/ProjectFonts.h"

#include <QFont>
#include <QFontMetricsF>
#include <QTextBoundaryFinder>

#include <algorithm>
#include <cmath>

namespace kk::render {

TitleStyle resolveCaptionStyle(const ClipData& caption, const TrackData* track, int64_t localFrame,
    QSize canvas, double scale, CaptionPlacement* placement)
{
    namespace s = subtitles;
    static const QString kLeft = QStringLiteral("left");
    static const QString kRight = QStringLiteral("right");
    static const QString kTop = QStringLiteral("top");
    static const QString kMiddle = QStringLiteral("middle");
    auto color = [&](const QString& key, const QColor& fallback) {
        const QColor c = s::styleStatic(caption, track, key).value<QColor>();
        return c.isValid() ? c : fallback;
    };
    TitleStyle t;
    t.text = s::captionText(caption);
    t.font = fonts::projectFamily(s::styleStatic(caption, track, keys::Font).toString());
    t.bold = s::styleStatic(caption, track, keys::Bold).toBool();
    t.italic = s::styleStatic(caption, track, keys::Italic).toBool();
    const QString align = s::styleStatic(caption, track, keys::Align).toString();
    t.align = align == kLeft ? 0 : align == kRight ? 2 : 1;
    t.color = color(keys::Color, Qt::white);
    t.outlineColor = color(keys::OutlineColor, Qt::black);
    t.bgColor = color(keys::BgColor, Qt::black);
    t.bgEnabled = s::styleStatic(caption, track, keys::BgEnabled).toBool();
    t.shadow = s::styleStatic(caption, track, keys::Shadow).toBool();
    t.size = std::max(1.0, s::styleValue(caption, track, keys::Size, localFrame));
    t.tracking = s::styleValue(caption, track, keys::Tracking, localFrame);
    t.lineSpacing = std::max(10.0, s::styleValue(caption, track, keys::LineSpacing, localFrame));
    t.outlineWidth = std::max(0.0, s::styleValue(caption, track, keys::OutlineWidth, localFrame));
    t.bgOpacity
        = std::clamp(s::styleValue(caption, track, keys::BgOpacity, localFrame), 0.0, 100.0);
    t.canvas = canvas;
    t.scale = scale;
    if (placement) {
        const QString pos = s::styleStatic(caption, track, s::Position).toString();
        placement->position = pos == kTop ? 1 : pos == kMiddle ? 2 : 0;
        placement->marginV
            = std::clamp(s::styleValue(caption, track, s::MarginV, localFrame), 0.0, 50.0) / 100;
        placement->marginH
            = std::clamp(s::styleValue(caption, track, s::MarginH, localFrame), 0.0, 50.0) / 100;
    }
    return t;
}

namespace {

/// Grapheme clusters of @p text before UTF-16 offset @p upTo, line breaks not counted (the unit
/// of TitleStyle::writeOnStart / writeOnEnd).
int clustersBefore(const QString& text, int upTo)
{
    int count = 0;
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    int from = 0;
    for (int to = finder.toNextBoundary(); to > 0 && from < upTo; from = to, to = finder.toNextBoundary()) {
        const QString piece = text.mid(from, to - from);
        if (piece == QLatin1String("\n") || piece == QLatin1String("\r")
            || piece == QLatin1String("\r\n"))
            continue;
        ++count;
    }
    return count;
}

/// Text metrics the way TitleRenderer lays the block out.
struct BlockMetrics
{
    QFont font;
    double pixel = 0;
    double ascent = 0;
    double descent = 0;
    double lineStep = 0;
    double blockWidth = 0;
    double blockHeight = 0;
    double left = 0;
    double top = 0;
    QStringList lines;
    QVector<double> lineWidth;
    QVector<double> lineX;

    BlockMetrics(const TitleStyle& s)
    {
        font = QFont(s.font);
        pixel = s.size * s.scale;
        font.setPixelSize(std::max(1, int(std::lround(pixel))));
        font.setBold(s.bold);
        font.setItalic(s.italic);
        font.setLetterSpacing(QFont::PercentageSpacing, std::max(1.0, 100.0 + s.tracking));
        font.setHintingPreference(QFont::PreferNoHinting);
        const QFontMetricsF fm(font);
        ascent = fm.ascent();
        descent = fm.descent();
        lines = s.text.split(QLatin1Char('\n'));
        lineStep = fm.lineSpacing() * s.lineSpacing / 100.0;
        for (const QString& line : std::as_const(lines)) {
            lineWidth.append(fm.horizontalAdvance(line));
            blockWidth = std::max(blockWidth, lineWidth.last());
        }
        blockHeight = ascent + descent + (lines.size() - 1) * lineStep;
        const double anchorX = s.posX * s.canvas.width();
        left = s.anchor == 0 ? anchorX : s.anchor == 2 ? anchorX - blockWidth : anchorX - blockWidth * 0.5;
        top = (1.0 - s.posY) * s.canvas.height() - blockHeight * 0.5;
        for (int i = 0; i < lines.size(); ++i)
            lineX.append(s.align == 0 ? 0.0
                    : s.align == 2    ? blockWidth - lineWidth[i]
                                      : (blockWidth - lineWidth[i]) * 0.5);
    }
    [[nodiscard]] double advance(const QString& text) const { return QFontMetricsF(font).horizontalAdvance(text); }
};

constexpr double kBounceUs = 350000.0;

} // namespace

CaptionFrame resolveCaptionFrame(const ClipData& caption, const TrackData* track,
    int64_t localFrame, Rational fps, QSize canvas, double scale, CaptionPlacement* placement)
{
    namespace s = subtitles;
    TitleStyle base = resolveCaptionStyle(caption, track, localFrame, canvas, scale, placement);
    const s::AnimParams p = s::animParams(caption, track);
    if (p.anim == s::CaptionAnim::None || base.text.isEmpty())
        return {base, base};

    const int64_t durationUs = framesToUs(caption.duration, fps);
    const double t = double(framesToUs(localFrame, fps));
    const auto words = s::wordTimings(
        base.text, caption.title.staticValue(s::WordTimes).toString(), durationUs);
    const auto chunks = s::chunkCaption(base.text, words, p.wordsPerLine, p.maxLines, durationUs);
    const s::CaptionChunk& ch = s::chunkAt(chunks, int64_t(t));

    TitleStyle rest = base;
    rest.text = ch.text;
    const int n = clustersBefore(ch.text, int(ch.text.size()));
    const int cur = s::currentWord(ch, int64_t(t));
    auto wordFrom = [&](int i) { return clustersBefore(ch.text, ch.begin[i]); };
    auto wordTo = [&](int i) { return clustersBefore(ch.text, ch.begin[i] + int(ch.words[i].text.size())); };

    std::vector<TitleStyle> layers;
    // One text layer: clusters [a, b) of the chunk, in @p color, moved @p dy px down (output
    // pixels), its size and opacity scaled.
    auto text = [&](int a, int b, const QColor& color, bool bg, double sizeMul = 1.0,
                    double dy = 0.0, double opacity = 1.0) {
        TitleStyle l = rest;
        l.bgEnabled = bg;
        l.color = color;
        l.writeOnStart = n > 0 ? double(a) / n : 0.0;
        l.writeOnEnd = n > 0 ? double(b) / n : 0.0;
        l.size = rest.size * sizeMul;
        l.posY = rest.posY - dy / std::max(1, canvas.height());
        l.opacity = rest.opacity * std::clamp(opacity, 0.0, 1.0);
        layers.push_back(std::move(l));
        return &layers.back();
    };
    // The background box of the style behind everything (a text layer showing no letters).
    auto backdrop = [&](double sizeMul = 1.0, double dy = 0.0, double opacity = 1.0) {
        if (rest.bgEnabled)
            text(0, 0, rest.color, true, sizeMul, dy, opacity);
    };
    const double intro = std::clamp((t - double(ch.startUs)) / double(s::kIntroUs), 0.0, 1.0);
    const double peak = p.scalePercent / 100.0;

    switch (p.anim) {
    case s::CaptionAnim::WordHighlight: {
        backdrop();
        BlockMetrics m(rest);
        if (cur < 0) {
            text(0, n, rest.color, false);
        } else if (p.box) {
            // A box in the highlight colour behind the word, the word keeps the text colour.
            const int line = ch.line[cur];
            const int lineStart = int(ch.text.lastIndexOf(QLatin1Char('\n'), ch.begin[cur] - 1)) + 1;
            const QString lineText = m.lines.value(line);
            const double x = m.left + m.lineX.value(line)
                + m.advance(lineText.left(ch.begin[cur] - lineStart));
            const double w = m.advance(ch.words[cur].text);
            const double y = m.top + line * m.lineStep;
            const double padX = m.pixel * 0.18;
            const double padY = m.pixel * 0.05;
            TitleStyle box;
            box.kind = TitleStyle::Kind::Shape;
            box.shape = TitleStyle::Shape::Rounded;
            box.color = p.highlight;
            box.canvas = canvas;
            box.scale = scale;
            box.posX = (x + w / 2) / canvas.width();
            box.posY = 1.0 - (y + (m.ascent + m.descent) / 2) / canvas.height();
            box.shapeWidth = (w + 2 * padX) / scale;
            box.shapeHeight = (m.ascent + m.descent + 2 * padY) / scale;
            box.cornerRadius = m.pixel * 0.22 / scale;
            box.outlineWidth = 0;
            box.opacity = rest.opacity;
            layers.push_back(box);
            text(0, n, rest.color, false);
        } else {
            text(0, wordFrom(cur), rest.color, false);
            text(wordTo(cur), n, rest.color, false);
            text(wordFrom(cur), wordTo(cur), p.highlight, false);
        }
        break;
    }
    case s::CaptionAnim::WordByWord:
        backdrop();
        text(0, cur < 0 ? 0 : wordTo(cur), rest.color, false);
        break;
    case s::CaptionAnim::PopIn: {
        // Size 40 % -> peak -> 1 over the intro; the first 60 % grow, the rest settles.
        const double e = s::ease(p.ease, intro);
        double size = 1.0;
        if (intro < 1.0)
            size = e < 0.6 ? 0.4 + (peak - 0.4) * s::ease(p.ease, e / 0.6)
                           : peak + (1.0 - peak) * s::ease(p.ease, (e - 0.6) / 0.4);
        backdrop(size, 0, std::min(1.0, intro * 4));
        text(0, n, rest.color, false, size, 0, std::min(1.0, intro * 4));
        break;
    }
    case s::CaptionAnim::Typewriter: {
        backdrop();
        int end = 0;
        if (cur >= 0) {
            const s::CaptionWord& w = ch.words[cur];
            const double frac = w.endUs > w.startUs
                ? std::clamp((t - double(w.startUs)) / double(w.endUs - w.startUs), 0.0, 1.0)
                : 1.0;
            const int a = wordFrom(cur);
            end = a + int(std::lround(frac * (wordTo(cur) - a)));
        }
        text(0, end, rest.color, false);
        break;
    }
    case s::CaptionAnim::Bounce: {
        backdrop();
        // Words that have settled are one layer; the ones still falling each have their own.
        int settled = 0;
        while (settled <= cur && t - double(ch.words[settled].startUs) >= kBounceUs)
            ++settled;
        if (settled > 0)
            text(0, wordTo(settled - 1), rest.color, false);
        const double height = rest.size * scale * peak * 0.6;
        for (int i = settled; i <= cur; ++i) {
            const double tau = (t - double(ch.words[i].startUs)) / kBounceUs;
            const double dy = height * (1 - tau) * (1 - tau) * std::abs(std::cos(tau * 2.5 * M_PI));
            text(wordFrom(i), wordTo(i), rest.color, false, 1.0, -dy, std::min(1.0, tau * 6));
        }
        break;
    }
    case s::CaptionAnim::FadeUp: {
        const double e = s::ease(p.ease, intro);
        const double rise = (1.0 - e) * rest.size * scale * 0.6;
        backdrop(1.0, rise, e);
        text(0, n, rest.color, false, 1.0, rise, e);
        break;
    }
    case s::CaptionAnim::KaraokeFill: {
        backdrop();
        text(0, n, rest.color, false);
        TitleStyle* fill = text(0, n, p.highlight, false);
        fill->shadow = false;
        BlockMetrics m(rest);
        fill->lineReveal.assign(size_t(m.lines.size()), 0.0);
        if (cur >= 0) {
            for (int line = 0; line < m.lines.size(); ++line)
                fill->lineReveal[size_t(line)] = line < ch.line[cur] ? 1.0 : 0.0;
            const s::CaptionWord& w = ch.words[cur];
            const double frac = w.endUs > w.startUs
                ? std::clamp((t - double(w.startUs)) / double(w.endUs - w.startUs), 0.0, 1.0)
                : 1.0;
            const int line = ch.line[cur];
            const int lineStart = int(ch.text.lastIndexOf(QLatin1Char('\n'), ch.begin[cur] - 1)) + 1;
            const QString lineText = m.lines.value(line);
            const double before = m.advance(lineText.left(ch.begin[cur] - lineStart));
            const double word = m.advance(ch.words[cur].text);
            const double width = m.lineWidth.value(line);
            fill->lineReveal[size_t(line)]
                = width > 0 ? std::clamp((before + frac * word) / width, 0.0, 1.0) : 1.0;
            // The rest of the line after a finished last word is whole.
            if (frac >= 1.0 && ch.begin[cur] + int(w.text.size()) >= lineStart + int(lineText.size()))
                fill->lineReveal[size_t(line)] = 1.0;
        }
        break;
    }
    case s::CaptionAnim::None:
        break;
    }
    if (layers.empty()) // nothing to show yet: a layer without letters keeps the stack non-empty
        text(0, 0, rest.color, false);
    TitleStyle out = rest;
    out.stack = std::move(layers);
    return {out, rest};
}

QPointF captionOffset(
    const QRectF& rect, QSize canvas, int align, const CaptionPlacement& placement)
{
    const double w = canvas.width();
    const double h = canvas.height();
    double dx = 0;
    if (align == 0)
        dx = w * placement.marginH - rect.left();
    else if (align == 2)
        dx = w * (1.0 - placement.marginH) - rect.right();
    double dy = 0;
    if (placement.position == 0)
        dy = h * (1.0 - placement.marginV) - rect.bottom();
    else if (placement.position == 1)
        dy = h * placement.marginV - rect.top();
    return {dx, dy};
}

const ClipData* captionAt(const TrackData& track, int64_t frame)
{
    const ClipData* c = track.clipAt(frame);
    if (!c || !c->enabled || c->kind != ClipKind::Subtitle)
        return nullptr;
    return subtitles::captionText(*c).isEmpty() ? nullptr : c;
}

} // namespace kk::render
