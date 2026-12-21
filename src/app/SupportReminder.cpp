#include "app/SupportReminder.h"

#include "ui/help/Guide.h"

#include <QCoreApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QUrl>

namespace kk::support {

namespace {
constexpr char kLaunches[] = "support/launches";
constexpr char kNever[] = "support/neverRemind";
} // namespace

bool dueAt(int launch)
{
    return launch == 5 || launch == 10 || launch == 25 || launch == 50;
}

int countLaunch()
{
    QSettings s;
    const int n = s.value(QLatin1String(kLaunches), 0).toInt() + 1;
    s.setValue(QLatin1String(kLaunches), n);
    return n;
}

void setNeverRemind(bool never)
{
    QSettings().setValue(QLatin1String(kNever), never);
}

bool neverRemind()
{
    return QSettings().value(QLatin1String(kNever), false).toBool();
}

bool maybeShow(QWidget* parent)
{
    if (!dueAt(countLaunch()) || neverRemind())
        return false;
    auto* box = new QMessageBox(parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setIcon(QMessageBox::NoIcon);
    box->setWindowTitle(QCoreApplication::translate("kk::support", "Support Kinoklip"));
    box->setText(QCoreApplication::translate("kk::support",
        "Kinoklip is free and made by one person. If it helps you, a small tip on Ko-fi keeps "
        "it going."));
    QPushButton* kofi = box->addButton(
        QCoreApplication::translate("kk::support", "Support on Ko-fi"), QMessageBox::AcceptRole);
    box->addButton(QCoreApplication::translate("kk::support", "Not Now"), QMessageBox::RejectRole);
    QPushButton* never = box->addButton(
        QCoreApplication::translate("kk::support", "Never Remind Me Again"),
        QMessageBox::DestructiveRole);
    box->setDefaultButton(kofi);
    QObject::connect(box, &QMessageBox::buttonClicked, box, [kofi, never, parent](QAbstractButton* b) {
        if (b == kofi)
            guide::openUrl(QUrl(QLatin1String(kofiUrl)), parent);
        else if (b == never)
            setNeverRemind(true);
    });
    box->open();
    return true;
}

} // namespace kk::support
