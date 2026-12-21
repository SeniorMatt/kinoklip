// The support reminder: on the 5th, 10th, 25th and 50th start only, and never again once the
// user says so.
#include "app/SupportReminder.h"

#include <QApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTest>
#include <QWidget>

using namespace kk;

class TestSupportReminder : public QObject {
    Q_OBJECT
private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("kinoklip-tests"));
        QCoreApplication::setApplicationName(QStringLiteral("test_supportreminder"));
        QSettings().clear();
    }

    void dueOnlyOnTheChosenLaunches()
    {
        QList<int> due;
        for (int i = 1; i <= 100; ++i)
            if (support::dueAt(i))
                due << i;
        QCOMPARE(due, (QList<int>{5, 10, 25, 50}));
    }

    void showsOnTheFifthStartAndNeverRemindEndsIt()
    {
        QSettings().clear();
        QWidget window;
        for (int i = 1; i <= 4; ++i)
            QVERIFY(!support::maybeShow(&window));
        QVERIFY(support::maybeShow(&window)); // 5th
        auto* box = window.findChild<QMessageBox*>();
        QVERIFY(box);
        QPushButton* never = nullptr;
        for (QAbstractButton* b : box->buttons())
            if (box->buttonRole(b) == QMessageBox::DestructiveRole)
                never = qobject_cast<QPushButton*>(b);
        QVERIFY(never);
        never->click();
        QVERIFY(support::neverRemind());
        for (int i = 6; i <= 60; ++i)
            QVERIFY(!support::maybeShow(&window)); // not on the 10th, 25th or 50th
    }
};

QTEST_MAIN(TestSupportReminder)
#include "test_supportreminder.moc"
