// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/color/ColorMatchPanel.h"

#include "render/GradeEval.h"
#include "ui/color/ColorFrameSource.h"
#include "ui/color/ColorSession.h"
#include "ui/color/ColorViewerOverlay.h"
#include "ui/common/UiFonts.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QToolButton>
#include <QVBoxLayout>

#include <numeric>

namespace kk {

using grademath::ChartGamma;

/// The 24 patches: the reference colour on top, the measured one and the corrected one below,
/// with their errors.
class ColorPatchView : public QWidget
{
public:
    explicit ColorPatchView(QWidget* parent)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("ColorMatchPatches"));
        setMinimumSize(216, 96);
    }

    void setSolve(const std::array<colormatch::Rgb, colormatch::kPatches>& before,
        const colormatch::ChartSolve& solve, ChartGamma target)
    {
        m_before = before;
        m_solve = solve;
        m_target = target;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        const double w = double(width()) / colormatch::kColumns;
        const double h = double(height()) / colormatch::kRows;
        p.setFont(uifonts::font(uifonts::Role::Ruler, font()));
        const auto color = [](const colormatch::Rgb& c) {
            return QColor::fromRgbF(std::clamp(c[0], 0.0f, 1.0f), std::clamp(c[1], 0.0f, 1.0f),
                std::clamp(c[2], 0.0f, 1.0f));
        };
        for (int i = 0; i < colormatch::kPatches; ++i) {
            const QRectF cell = QRectF((i % colormatch::kColumns) * w,
                (i / colormatch::kColumns) * h, w, h).adjusted(1, 1, -1, -1);
            const colormatch::Rgb linear = colormatch::referenceLinear(i);
            colormatch::Rgb ref;
            for (int k = 0; k < 3; ++k)
                ref[size_t(k)] = grademath::chartEncode(
                    m_target, std::max(0.0f, linear[size_t(k)]));
            p.fillRect(cell, color(ref));
            if (!m_solve.valid)
                continue;
            const QRectF left(cell.left(), cell.center().y(), cell.width() / 2, cell.height() / 2);
            const QRectF right = left.translated(cell.width() / 2, 0);
            p.fillRect(left, color(m_before[size_t(i)]));
            p.fillRect(right, color(m_solve.after[size_t(i)]));
            // The errors on the reference half, in the colour that reads there.
            p.setPen(grademath::luma(ref.data()) > 0.45f ? Qt::black : Qt::white);
            p.drawText(QRectF(cell.left(), cell.top(), cell.width(), cell.height() / 2),
                Qt::AlignCenter,
                QStringLiteral("%1 → %2")
                    .arg(m_solve.errorBefore[size_t(i)], 0, 'f', 0)
                    .arg(m_solve.errorAfter[size_t(i)], 0, 'f', 1));
        }
    }

private:
    std::array<colormatch::Rgb, colormatch::kPatches> m_before {};
    colormatch::ChartSolve m_solve;
    ChartGamma m_target = ChartGamma::Gamma24;
};

ColorMatchPanel::ColorMatchPanel(ColorSession* session, ColorFrameSource* frames,
    ColorViewerOverlay* overlay, QWidget* parent)
    : QWidget(parent)
    , m_session(session)
    , m_frames(frames)
    , m_overlay(overlay)
{
    setObjectName(QStringLiteral("ColorMatchPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 4, 8, 4);
    layout->setSpacing(4);
    const auto gammas = [this](const QString& name, const QString& tip) {
        auto* box = new QComboBox(this);
        box->setObjectName(name);
        box->setToolTip(tip);
        const std::pair<QString, ChartGamma> entries[] = {{tr("sRGB"), ChartGamma::SRgb},
            {tr("Rec.709 (gamma 2.4)"), ChartGamma::Gamma24},
            {tr("Gamma 2.2"), ChartGamma::Gamma22}, {tr("Gamma 2.6"), ChartGamma::Gamma26},
            {tr("Linear"), ChartGamma::Linear}, {tr("Rec.709 camera"), ChartGamma::Rec709}};
        for (const auto& [text, value] : entries)
            box->addItem(text, int(value));
        box->setCurrentIndex(1);
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(8);
        return box;
    };
    auto* choices = new QHBoxLayout;
    choices->addWidget(new QLabel(tr("Source"), this));
    m_source = gammas(QStringLiteral("ColorMatchSource"),
        tr("The gamma of the footage with the chart in it"));
    choices->addWidget(m_source, 1);
    choices->addWidget(new QLabel(tr("Target"), this));
    m_target = gammas(QStringLiteral("ColorMatchTarget"), tr("The gamma of the result"));
    choices->addWidget(m_target, 1);
    layout->addLayout(choices);
    auto* actions = new QHBoxLayout;
    m_grid = new QToolButton(this);
    m_grid->setObjectName(QStringLiteral("ColorMatchGrid"));
    m_grid->setText(tr("Chart Grid"));
    m_grid->setCheckable(true);
    m_grid->setChecked(true);
    m_grid->setToolTip(tr("Show the grid over the viewer: drag its corners onto the chart, the "
                          "dark skin patch at the top left"));
    m_match = new QToolButton(this);
    m_match->setObjectName(QStringLiteral("ColorMatchButton"));
    m_match->setText(tr("Match"));
    m_match->setToolTip(tr("Correct the picture so the chart shows its published colours"));
    actions->addWidget(m_grid);
    actions->addWidget(m_match);
    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("ColorMatchSummary"));
    m_summary->setWordWrap(true);
    actions->addWidget(m_summary, 1);
    layout->addLayout(actions);
    m_patches = new ColorPatchView(this);
    layout->addWidget(m_patches, 1);
    connect(m_grid, &QToolButton::toggled, this, &ColorMatchPanel::syncGrid);
    connect(m_match, &QToolButton::clicked, this, [this] { match(); });
}

ChartGamma ColorMatchPanel::sourceGamma() const
{
    return ChartGamma(m_source->currentData().toInt());
}

ChartGamma ColorMatchPanel::targetGamma() const
{
    return ChartGamma(m_target->currentData().toInt());
}

void ColorMatchPanel::setShown(bool shown)
{
    m_shown = shown;
    syncGrid();
}

void ColorMatchPanel::syncGrid()
{
    if (m_overlay)
        m_overlay->setChartVisible(m_shown && m_grid->isChecked());
}

ClipGrade ColorMatchPanel::gradeBefore() const
{
    ClipGrade g = m_session->grade();
    const GradeNode* last = g.node(g.output);
    if (last && last->label == tr("Color Match"))
        gradeops::removeNode(g, last->id);
    return g;
}

bool ColorMatchPanel::match()
{
    if (!m_session->hasGrade() || !m_overlay || m_frames->input().isNull()) {
        m_summary->setText(tr("There is no picture to read."));
        return false;
    }
    ClipGrade grade = gradeBefore();
    QImage picture = m_frames->input().copy();
    if (!grade.isEmpty())
        render::applyGrade(grade, m_session->gradeFrame(), picture);
    const auto measured = colormatch::samplePatches(picture, m_overlay->chartQuad());
    m_solve = colormatch::solveChart(measured, sourceGamma(), targetGamma());
    m_patches->setSolve(measured, m_solve, targetGamma());
    const auto mean = [](const std::array<double, colormatch::kPatches>& e) {
        return std::accumulate(e.begin(), e.end(), 0.0) / colormatch::kPatches;
    };
    // A solve that does not come near the chart read something else.
    if (!m_solve.valid || mean(m_solve.errorAfter) > 15.0
        || mean(m_solve.errorAfter) >= mean(m_solve.errorBefore)) {
        m_summary->setText(tr("No correction: put the grid's corners on the chart, the dark "
                              "skin patch at the top left."));
        return false;
    }
    if (grade.isEmpty())
        gradeops::initialize(grade);
    const quint64 id = gradeops::addSerialNode(grade, grade.output);
    GradeNode* n = grade.node(id);
    if (!n)
        return false;
    n->label = tr("Color Match");
    colormatch::write(m_solve, sourceGamma(), targetGamma(), *n);
    if (!m_session->commit(grade, tr("Color Match")))
        return false;
    m_session->selectNode(id);
    m_summary->setText(tr("Mean error %1 → %2 (Delta E 2000), exposure %3 stops")
                           .arg(mean(m_solve.errorBefore), 0, 'f', 1)
                           .arg(mean(m_solve.errorAfter), 0, 'f', 1)
                           .arg(m_solve.exposure, 0, 'f', 2));
    return true;
}

void ColorMatchPanel::resetAll()
{
    const ClipGrade before = gradeBefore();
    if (before != m_session->grade())
        m_session->commit(before, tr("Reset Color Match"));
    m_solve = {};
    m_patches->setSolve({}, m_solve, targetGamma());
    m_summary->clear();
}

} // namespace kk
