// SPDX-License-Identifier: GPL-3.0-or-later
// The Color page's Primaries panel never draws a value over a label or another value, whatever
// the width, the font size or the glyph widths of the platform (Windows hinting makes the same
// font wider): its rows fit by their real font metrics, taking steps down a ladder when they
// have to (shorter Auto text, a smaller font), in the Resolve look and in the compact look.
#include "app/Theme.h"
#include "ui/color/ColorWidgets.h"
#include "ui/common/Resources.h"
#include "ui/common/StyleTokens.h"
#include "ui/inspector/ValueField.h"

#include <QApplication>
#include <QDir>
#include <QLabel>
#include <QLayout>
#include <QSettings>
#include <QStandardPaths>
#include <QTest>
#include <QToolButton>

using namespace kk;

namespace {

/// Every control that carries text, in panel coordinates.
struct Item
{
    const QWidget* w;
    QRect r;
    QString text;
    int needed; ///< width the text needs
};

QList<Item> items(const PrimariesPanel& panel, bool compactWells)
{
    QList<Item> out;
    const auto add = [&](const QWidget* w, const QString& text, int extra) {
        if (!w->isVisibleTo(&panel))
            return;
        const QFontMetrics fm(w->font());
        out.append({w, QRect(w->mapTo(&panel, QPoint(0, 0)), w->size()), text,
            fm.horizontalAdvance(text) + extra});
    };
    for (const auto* l : panel.findChildren<QLabel*>())
        add(l, l->text(), 0);
    for (const auto* b : panel.findChildren<QToolButton*>())
        add(b, b->text(), 0);
    for (const auto* f : panel.findChildren<ValueField*>())
        add(f, f->textForValue(f->value()), compactWells ? 4 : 12); // the field's own padding
    return out;
}

} // namespace

class TestPrimariesFit : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_primariesfit"));
        QSettings().clear();
        initResources();
    }

    void noTextOverlapsAnother_data()
    {
        QTest::addColumn<bool>("resolve");
        QTest::addColumn<int>("width");
        QTest::addColumn<double>("pointSize");
        for (const bool resolve : {false, true}) {
            for (const int width : {500, 580, 700, 900}) {
                for (const double pt : {9.0, 11.0, 13.0}) {
                    QTest::addRow("%s-%d-%gpt", resolve ? "resolve" : "compact", width, pt)
                        << resolve << width << pt;
                }
            }
        }
    }

    void noTextOverlapsAnother()
    {
        QFETCH(bool, resolve);
        QFETCH(int, width);
        QFETCH(double, pointSize);
        theme::setResolveLook(resolve);
        theme::apply(*qApp);
        QFont base = QApplication::font();
        base.setPointSizeF(pointSize);
        QApplication::setFont(base);

        PrimariesPanel panel(nullptr);
        panel.setMinimumWidth(72); // as PanelSplitter does: the panel can be narrower than its rows
        panel.resize(width, 330);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        QTest::qWait(50);

        const QList<Item> all = items(panel, resolve);
        QVERIFY(all.size() > 20);
        const QString where = QStringLiteral("level %1").arg(panel.fitLevel());
        for (qsizetype i = 0; i < all.size(); ++i) {
            const Item& a = all[i];
            // The text fits its control (a 2 px slack for rounding).
            QVERIFY2(a.r.width() + 2 >= a.needed,
                qPrintable(QStringLiteral("'%1' needs %2 px, has %3 (%4)")
                        .arg(a.text).arg(a.needed).arg(a.r.width()).arg(where)));
            for (qsizetype j = i + 1; j < all.size(); ++j) {
                const Item& b = all[j];
                if (a.w->isAncestorOf(b.w) || b.w->isAncestorOf(a.w))
                    continue;
                QVERIFY2(!a.r.intersects(b.r),
                    qPrintable(QStringLiteral("'%1' overlaps '%2' (%3)")
                            .arg(a.text, b.text, where)));
            }
        }
        // No row is squeezed under its minimum: nothing is cut off at the right edge either.
        // (a column of 500 px at a large font may be narrower than the smallest step: no text
        // overlaps then either, which is checked above)
        if (panel.layout() && width >= 580)
            QVERIFY2(panel.layout()->minimumSize().width() <= panel.width(), qPrintable(where));
    }

    void normalSizesAreKeptWhenTheyFit()
    {
        theme::setResolveLook(true);
        theme::apply(*qApp);
        QApplication::setFont(QFont(QApplication::font().family(), 9));
        PrimariesPanel panel(nullptr);
        panel.setMinimumWidth(72);
        panel.resize(900, 330);
        panel.show();
        QVERIFY(QTest::qWaitForWindowExposed(&panel));
        QCOMPARE(panel.fitLevel(), 0);
    }
};

QTEST_MAIN(TestPrimariesFit)
#include "test_primariesfit.moc"
