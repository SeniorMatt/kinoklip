// SPDX-License-Identifier: GPL-3.0-or-later
// InspectorPanel, curves of audio effects (spec 386): the De-Hummer's frequency response and the
// Multiband Compressor's three level curves.
#include "core/AudioEffectKeys.h"
#include "render/MoreFx.h"
#include "ui/common/SchemeColors.h"
#include "ui/inspector/InspectorPanel.h"
#include "ui/inspector/ParamGroupBox.h"

#include <QPainter>
#include <QPainterPath>
#include <QWidget>

#include <algorithm>
#include <cmath>

namespace kk {

namespace {

class AudioFxCurve final : public QWidget
{
public:
    AudioFxCurve(const EffectInstance& fx)
        : m_multiband(fx.type == QLatin1String(afxid::Multiband))
        , m_params(fx.params)
    {
        setObjectName(QStringLiteral("AudioFxCurve"));
        setFixedHeight(90);
        setMinimumWidth(120);
    }
    void setParams(const ParamSet& params)
    {
        if (params == m_params)
            return;
        m_params = params;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const SchemeColors& sc = schemeColors();
        QPainter p(this);
        p.fillRect(rect(), sc.view);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(2, 2, -2, -2);
        p.setPen(QPen(sc.grid, 1));
        for (int i = 1; i < 4; ++i) {
            p.drawLine(QPointF(r.left() + r.width() * i / 4, r.top()),
                QPointF(r.left() + r.width() * i / 4, r.bottom()));
            p.drawLine(QPointF(r.left(), r.top() + r.height() * i / 4),
                QPointF(r.right(), r.top() + r.height() * i / 4));
        }
        p.setClipRect(r);
        const int n = std::max(2, int(r.width()));
        auto curve = [&](const QColor& color, auto yOf) {
            QPainterPath path;
            for (int i = 0; i <= n; ++i) {
                const double t = double(i) / n;
                const QPointF at(r.left() + t * r.width(), r.bottom() - yOf(t) * r.height());
                i == 0 ? path.moveTo(at) : path.lineTo(at);
            }
            p.setPen(QPen(color, 1.5));
            p.drawPath(path);
        };
        if (m_multiband) {
            // Level in (-60 ... 0 dB) against level out, one line per band.
            const dsp::MultibandSettings s = dsp::MultibandSettings::from(m_params);
            const QColor colors[] = {sc.negative, sc.positive, sc.focus};
            for (int b = 0; b < 3; ++b)
                curve(colors[b],
                    [&](double t) { return (s.outputDb(b, t * 60.0 - 60.0) + 60.0) / 60.0; });
        } else {
            // 20 Hz ... 2 kHz (where hum lives), 0 dB near the top, -48 dB at the bottom.
            const dsp::DeHummerSettings s = dsp::DeHummerSettings::from(m_params);
            curve(sc.neutral, [&](double t) {
                return 0.9 + 0.9 * s.responseDb(20.0 * std::pow(100.0, t)) / 48.0;
            });
        }
    }

private:
    bool m_multiband;
    ParamSet m_params;
};

} // namespace

void InspectorPanel::buildAudioCurve(ParamGroupBox* group, const EffectInstance& fx)
{
    if (fx.type != QLatin1String(afxid::DeHummerFx) && fx.type != QLatin1String(afxid::Multiband))
        return;
    auto* view = new AudioFxCurve(fx);
    view->setToolTip(fx.type == QLatin1String(afxid::Multiband)
            ? tr("Level out against level in: low (red), mid (green) and high (blue) band")
            : tr("What the filter cuts, from 20 Hz to 2 kHz"));
    group->addWidgetRow(QString(), view);
    const quint64 id = fx.id;
    group->addHeaderRefresh([view, id](const ClipData& clip) {
        for (const EffectInstance& e : clip.effects) {
            if (e.id == id)
                view->setParams(e.params);
        }
    });
}

} // namespace kk
