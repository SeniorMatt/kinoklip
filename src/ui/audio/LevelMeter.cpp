// SPDX-License-Identifier: GPL-3.0-or-later
// LevelMeter — zone-coloured bars, hold marks and scale.
#include "ui/audio/LevelMeter.h"

#include "ui/audio/AudioScales.h"
#include "ui/audio/MeterModel.h"
#include "ui/common/SchemeColors.h"
#include "ui/common/UiFonts.h"

#include <QPainter>

namespace kk {

namespace {
constexpr int kBarWidth = 6;
constexpr int kBarGap = 2;
constexpr int kSurroundBarWidth = 16; ///< wide enough for "LFE" under its bar
constexpr int kScaleWidth = 22;
constexpr int kMinHeight = 60;
constexpr int kLabelHeight = 12; ///< 5.1 channel names under the bars
constexpr double kScaleMarks[] = {0.0, -6.0, -12.0, -18.0, -24.0, -36.0, -48.0, -60.0};
} // namespace

LevelMeter::LevelMeter(MeterModel* model, Source source, quint64 id, QWidget* parent)
    : QWidget(parent)
    , m_model(model)
    , m_source(source)
    , m_id(id)
{
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    connect(m_model, &MeterModel::changed, this, [this] {
        // The output meter grows to six bars (L R C LFE Ls Rs) while the main bus is 5.1.
        const bool surround = isSurround();
        if (surround != m_wasSurround) {
            m_wasSurround = surround;
            updateGeometry();
        }
        update();
    });
}

void LevelMeter::setScaleVisible(bool visible)
{
    m_scale = visible;
    updateGeometry();
    update();
}

void LevelMeter::setSource(Source source, quint64 id)
{
    m_source = source;
    m_id = id;
    update();
}

bool LevelMeter::isSurround() const
{
    return m_source == Source::Output && m_model->isSurround();
}

QSize LevelMeter::sizeHint() const
{
    const int bars = isSurround() ? 6 : 2;
    const int bw = isSurround() ? kSurroundBarWidth : kBarWidth;
    return {(m_scale ? kScaleWidth : 0) + bars * bw + (bars - 1) * kBarGap + 4,
        isSurround() ? 160 + kLabelHeight : 160};
}

QSize LevelMeter::minimumSizeHint() const
{
    const int bars = isSurround() ? 6 : 2;
    const int bw = isSurround() ? kSurroundBarWidth : kBarWidth;
    return {(m_scale ? kScaleWidth : 0) + bars * bw + (bars - 1) * kBarGap + 4,
        isSurround() ? kMinHeight + kLabelHeight : kMinHeight};
}

void LevelMeter::paintEvent(QPaintEvent*)
{
    const SchemeColors& sc = schemeColors();
    QPainter p(this);
    const bool surround = isSurround();
    MeterReading readings[6];
    int bars = 2;
    if (surround) {
        bars = 6;
        for (int c = 0; c < 6; ++c)
            readings[c] = m_model->surroundOutput(c);
    } else {
        const MeterReading r = m_source == Source::Track ? m_model->track(m_id)
            : m_source == Source::Bus                    ? m_model->bus(int(m_id))
                                                         : m_model->output();
        readings[0] = r;
        bars = r.mono ? 1 : 2;
    }
    const int left = m_scale ? kScaleWidth : 0;
    const int labelH = surround ? kLabelHeight : 0;
    const QRect area(left, 2, width() - left, height() - 4 - labelH);
    const int barWidth = std::max(3, (area.width() - 4 - (bars - 1) * kBarGap) / bars);
    auto yOf = [&](double db) {
        return area.bottom() - int(audioscale::meterPosition(db) * area.height());
    };

    if (m_scale) {
        const QFont f = uifonts::font(uifonts::Role::Tiny, font());
        p.setFont(f);
        p.setPen(sc.textDim);
        for (double mark : kScaleMarks) {
            const int y = yOf(mark);
            p.drawLine(left - 4, y, left - 1, y);
            p.drawText(QRect(0, y - 6, left - 5, 12), Qt::AlignRight | Qt::AlignVCenter,
                QString::number(int(mark)));
        }
    }

    const QColor trough = mixColors(sc.view, sc.shadow, 0.35);
    const int zoneNeutral = yOf(audioscale::kMeterNeutralDb);
    const int zoneNegative = yOf(audioscale::kMeterNegativeDb);
    for (int b = 0; b < bars; ++b) {
        const QRect bar(
            area.left() + 2 + b * (barWidth + kBarGap), area.top(), barWidth, area.height());
        p.fillRect(bar, trough);
        // Mono and stereo readings keep both sides in one entry; a 5.1 channel has its own.
        const MeterReading& r = surround ? readings[b] : readings[0];
        const int side = surround ? 0 : b;
        const int top = yOf(r.levelDb[side]);
        if (top < bar.bottom()) {
            // Fill each zone the bar reaches: positive below -18, neutral to -6, negative above.
            auto fill = [&](int from, int to, const QColor& c) {
                const int y0 = std::max(top, to);
                if (y0 < from)
                    p.fillRect(QRect(bar.left(), y0, bar.width(), from - y0), c);
            };
            fill(bar.bottom() + 1, zoneNeutral, sc.positive);
            fill(zoneNeutral, zoneNegative, sc.neutral);
            fill(zoneNegative, bar.top(), sc.negative);
        }
        if (r.holdDb[side] > audioscale::kMeterFloorDb) {
            const int y = yOf(r.holdDb[side]);
            const QColor c = r.holdDb[side] >= audioscale::kMeterNegativeDb ? sc.negative
                : r.holdDb[side] >= audioscale::kMeterNeutralDb             ? sc.neutral
                                                                         : sc.text;
            p.fillRect(QRect(bar.left(), y, bar.width(), 2), c);
        }
        if (surround) {
            p.setFont(uifonts::font(uifonts::Role::Tiny, font()));
            p.setPen(sc.textDim);
            p.drawText(QRect(bar.left() - 4, area.bottom() + 1, bar.width() + 8, kLabelHeight),
                Qt::AlignCenter, QString::fromLatin1(MeterModel::surroundLabel(b)));
        }
    }
}

} // namespace kk
