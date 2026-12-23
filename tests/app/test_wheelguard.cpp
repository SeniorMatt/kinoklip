// SPDX-License-Identifier: GPL-3.0-or-later
// Scrolling a panel never changes a setting (spec 359).
#include "app/WheelGuard.h"

#include <QComboBox>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QTest>
#include <QVBoxLayout>
#include <QWindow>

class TestWheelGuard : public QObject
{
    Q_OBJECT
private slots:
    void theWheelScrollsUntilAFieldIsClicked()
    {
        kk::wheelguard::install(*qApp);
        QScrollArea area;
        auto* inner = new QWidget;
        auto* column = new QVBoxLayout(inner);
        auto* combo = new QComboBox;
        combo->addItems({QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")});
        auto* spin = new QSpinBox;
        auto* slider = new QSlider(Qt::Horizontal);
        slider->setValue(50);
        for (QWidget* w : {static_cast<QWidget*>(combo), static_cast<QWidget*>(spin),
                 static_cast<QWidget*>(slider)})
            column->addWidget(w);
        column->addSpacing(2000);
        area.setWidget(inner);
        area.setWidgetResizable(true);
        area.resize(300, 300);
        area.show();
        QVERIFY(QTest::qWaitForWindowExposed(&area));
        area.setFocus();

        const auto wheel = [&](QWidget* w) {
            QTest::wheelEvent(area.windowHandle(), w->mapTo(&area, w->rect().center()), {0, -120});
            QCoreApplication::processEvents();
        };
        for (QWidget* w : {static_cast<QWidget*>(combo), static_cast<QWidget*>(spin),
                 static_cast<QWidget*>(slider)}) {
            area.verticalScrollBar()->setValue(0);
            QCoreApplication::processEvents();
            wheel(w);
            QVERIFY2(area.verticalScrollBar()->value() > 0, w->metaObject()->className());
            QVERIFY(!w->hasFocus());
        }
        QCOMPARE(combo->currentIndex(), 0);
        QCOMPARE(spin->value(), 0);
        QCOMPARE(slider->value(), 50);

        area.verticalScrollBar()->setValue(0);
        QCoreApplication::processEvents();
        area.activateWindow();
        combo->setFocus();
        if (!QTest::qWaitFor([&] { return combo->hasFocus(); }, 2000))
            QSKIP("this platform gives the window no focus");
        wheel(combo);
        QCOMPARE(combo->currentIndex(), 1);
        QCOMPARE(area.verticalScrollBar()->value(), 0);
    }
};

QTEST_MAIN(TestWheelGuard)
#include "test_wheelguard.moc"
