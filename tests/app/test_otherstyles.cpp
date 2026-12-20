// SPDX-License-Identifier: GPL-3.0-or-later
// Under a style that is not ours (Fusion here; Breeze is not installed on every machine) with the
// Resolve look off, nothing of the Resolve look shows: no Kinoklip icon set, no Kinoklip state
// colours (the red accent) in the common widgets. With the look on the Kinoklip style is forced.
#include "app/Theme.h"
#include "ui/common/Icons.h"
#include "ui/common/Resources.h"
#include "ui/common/StyleTokens.h"

#include <QApplication>
#include <QFile>
#include <QImage>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTest>
#include <QToolButton>
#include <QVBoxLayout>

using namespace kk;

namespace {

/// Pixels in @p image that are (nearly) the Kinoklip state red.
int redPixels(const QImage& image)
{
    const QColor red(230, 75, 61);
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor c = image.pixelColor(x, y);
            if (qAbs(c.red() - red.red()) < 6 && qAbs(c.green() - red.green()) < 6
                && qAbs(c.blue() - red.blue()) < 6)
                ++count;
        }
    }
    return count;
}

} // namespace

class TestOtherStyles : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_otherstyles"));
        QSettings().clear();
        initResources();
        theme::setResolveLook(false);
        theme::setStyle(QStringLiteral("Fusion"));
        theme::setColorScheme(QStringLiteral("BreezeDark"));
        theme::apply(*qApp);
    }

    void the_kinoklip_icon_set_is_not_used()
    {
        QVERIFY(!style::resolveLook());
        QVERIFY(!style::kinoklipActive());
        int checked = 0;
        for (const char* name : {"blade", "play", "edit", "folder", "audio", "export"}) {
            const QString n = QString::fromLatin1(name);
            if (!hasKinoklipIcon(n))
                continue;
            const QImage ours = icon(n).pixmap(24, 24).toImage();
            const QImage set = QIcon(QStringLiteral(":/icons/kinoklip/%1.svg").arg(n)).pixmap(24, 24).toImage();
            QVERIFY2(ours != set, name);
            ++checked;
        }
        QVERIFY(checked > 0);
    }

    void no_kinoklip_state_colours_in_common_widgets()
    {
        QVERIFY(!style::kinoklipActive());
        QWidget host;
        auto* layout = new QVBoxLayout(&host);
        auto* button = new QPushButton(QStringLiteral("Default"));
        button->setDefault(true);
        auto* edit = new QLineEdit(QStringLiteral("focus"));
        auto* tool = new QToolButton;
        tool->setText(QStringLiteral("Tool"));
        tool->setCheckable(true);
        tool->setChecked(true);
        tool->setProperty("kkToggle", true);
        layout->addWidget(button);
        layout->addWidget(edit);
        layout->addWidget(tool);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        edit->setFocus();
        QApplication::processEvents();
        for (QWidget* w : {static_cast<QWidget*>(button), static_cast<QWidget*>(edit), static_cast<QWidget*>(tool)})
            QCOMPARE(redPixels(w->grab().toImage()), 0);
        QMenu menu;
        menu.addAction(QStringLiteral("First"))->setCheckable(true);
        menu.addAction(QStringLiteral("Second"));
        menu.setActiveAction(menu.actions().last());
        menu.show();
        QVERIFY(QTest::qWaitForWindowExposed(&menu));
        QCOMPARE(redPixels(menu.grab().toImage()), 0);
    }

    void the_look_on_forces_the_kinoklip_style_and_off_gives_the_choice_back()
    {
        theme::setResolveLook(true);
        QVERIFY(style::kinoklipActive());
        QCOMPARE(theme::currentStyle(), QStringLiteral("Kinoklip"));
        theme::setResolveLook(false);
        QVERIFY(!style::kinoklipActive());
        QCOMPARE(theme::currentStyle(), QStringLiteral("Fusion"));
        QCOMPARE(theme::currentColorScheme(), QLatin1String(theme::kDefaultColorScheme));
    }
};

QTEST_MAIN(TestOtherStyles)
#include "test_otherstyles.moc"
