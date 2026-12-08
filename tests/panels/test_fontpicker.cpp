// SPDX-License-Identifier: GPL-3.0-or-later
// The font picker of the Text fields (issue 25): a searchable list, every name in its own face.
#include "ui/common/FontPicker.h"

#include <QApplication>
#include <QFontDatabase>
#include <QLineEdit>
#include <QListWidget>
#include <QSignalSpy>
#include <QTest>

using namespace kk;

class TestFontPicker : public QObject
{
    Q_OBJECT
private slots:
    void searchNarrowsTheListAndPutsPrefixFirst()
    {
        const QStringList all {QStringLiteral("Arial"), QStringLiteral("Noto Sans"),
            QStringLiteral("Open Sans"), QStringLiteral("Sans Forgetica"), QStringLiteral("Zilla")};
        QCOMPARE(FontPicker::matching(all, QString()), all);
        QCOMPARE(FontPicker::matching(all, QStringLiteral("  sans ")),
            (QStringList {QStringLiteral("Sans Forgetica"), QStringLiteral("Noto Sans"),
                QStringLiteral("Open Sans")}));
        QVERIFY(FontPicker::matching(all, QStringLiteral("nothing like it")).isEmpty());
    }

    void popupListsEveryFamilyInItsOwnFace()
    {
        const QStringList families = QFontDatabase::families();
        if (families.size() < 2)
            QSKIP("no fonts on this system");
        FontPickerPopup popup(families, families.first());
        QCOMPARE(popup.list()->count(), int(families.size()));
        QCOMPARE(popup.list()->item(1)->font().family(), families.at(1));
        QCOMPARE(popup.list()->currentItem()->text(), families.first());
    }

    void typingFiltersAndEnterPicks()
    {
        const QStringList families = QFontDatabase::families();
        if (families.size() < 2)
            QSKIP("no fonts on this system");
        const QString target = families.last();
        FontPickerPopup popup(families, QString());
        QSignalSpy picked(&popup, &FontPickerPopup::picked);
        popup.show();
        popup.search()->setText(target);
        QVERIFY(popup.shownNames().contains(target));
        QVERIFY(popup.shownNames().size() <= families.size());
        // The best match is current: a name that begins with the text comes first.
        const QString best = popup.list()->currentItem()->text();
        QVERIFY(best.startsWith(target, Qt::CaseInsensitive));
        QCOMPARE(popup.shownNames().first(), best);
        QTest::keyClick(popup.search(), Qt::Key_Return);
        QCOMPARE(picked.size(), 1);
        QCOMPARE(picked.first().first().toString(), best);
    }

    void buttonShowsTheFamilyInItsFace()
    {
        const QStringList families = QFontDatabase::families();
        if (families.isEmpty())
            QSKIP("no fonts on this system");
        FontPicker picker;
        QSignalSpy activated(&picker, &FontPicker::activated);
        picker.setFamily(families.first());
        QCOMPARE(picker.text(), families.first());
        QCOMPARE(picker.font().family(), families.first());
        QCOMPARE(activated.size(), 0); // setFamily never reports
    }
};

QTEST_MAIN(TestFontPicker)
#include "test_fontpicker.moc"
