// SPDX-License-Identifier: GPL-3.0-or-later
// PreferencesDialog implementation: System / User tabs, section list, stacked section pages.
// The standard pages themselves are in PreferencePages.cpp.
#include "ui/dialogs/PreferencesDialog.h"

#include "ui/common/DialogSizing.h"
#include "ui/common/FormTips.h"
#include "ui/common/Metrics.h"
#include "ui/common/SettingsPages.h"
#include "ui/common/TextFit.h"
#include "ui/common/UiFonts.h"
#include "ui/dialogs/SettingsIndex.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace kk {

namespace {

const QSize kDialogSize(860, 600); ///< Resolve's preferences window proportions
constexpr int kSectionListWidth = 200; ///< minimum; wider when a section name needs it
constexpr int kMarkMargin = 4;
constexpr int kMarkMs = 1500; ///< how long a setting asked for stays marked
constexpr const char* kPageId = "kkPageId";
constexpr int kTitlePointDelta = 2; ///< section title: base font + 2 pt
constexpr int kSectionRole = Qt::UserRole; ///< section id on list items
constexpr int kGroupRole = Qt::UserRole + 1; ///< group id on list items

QString groupTitle(const QString& group)
{
    return group == QLatin1String("system") ? PreferencesDialog::tr("System")
                                            : PreferencesDialog::tr("User");
}

/// Gives every form label of @p page the same minimum width, so fields of all pages in a
/// section start at the same x (pages are built independently).
void alignForms(QWidget* page)
{
    for (QFormLayout* form : page->findChildren<QFormLayout*>()) {
        // Left-aligned labels in one column, as in Resolve's preferences.
        form->setContentsMargins(0, 0, 0, 0);
        form->setHorizontalSpacing(metrics::kSpaceL);
        form->setVerticalSpacing(metrics::kSpaceM);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        for (int row = 0; row < form->rowCount(); ++row) {
            if (QLayoutItem* item = form->itemAt(row, QFormLayout::LabelRole)) {
                if (QWidget* label = item->widget())
                    label->setMinimumWidth(metrics::kFormLabelMinWidth);
            }
            if (QLayoutItem* item = form->itemAt(row, QFormLayout::FieldRole)) {
                if (auto* combo = qobject_cast<QComboBox*>(item->widget()))
                    combo->setMinimumWidth(metrics::kFormComboMinWidth);
            }
        }
    }
}

QLabel* heading(const QString& text, int pointDelta)
{
    auto* label = new QLabel(text);
    Q_UNUSED(pointDelta)
    label->setFont(uifonts::font(uifonts::Role::Heading, label->font()));
    return label;
}

/// The frame that points at a setting for a moment.
class SettingMark final : public QWidget
{
public:
    explicit SettingMark(QWidget* parent)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("SettingMark"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QColor fill = palette().color(QPalette::Highlight);
        painter.setPen(QPen(fill, 2));
        fill.setAlpha(45);
        painter.setBrush(fill);
        painter.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 4, 4);
    }
};

} // namespace

QVector<PreferencesSection> preferencesSections(const QVector<SettingsPageInfo>& pages)
{
    QVector<PreferencesSection> sections;
    for (const SettingsPageInfo& info : pages) {
        const QString id = info.section.isEmpty() ? info.id : info.section;
        auto it = std::find_if(
            sections.begin(), sections.end(), [&id](const PreferencesSection& s) { return s.id == id; });
        if (it == sections.end()) {
            sections.append(PreferencesSection {id, info.group, info.title, {}});
            it = sections.end() - 1;
        }
        it->pages.append(info);
        if (info.id == id) {
            // The page that owns the section id names it and decides its group.
            it->title = info.title;
            it->group = info.group;
        }
    }
    return sections;
}

PreferencesDialog::PreferencesDialog(const SettingsPageRegistry* registry, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Preferences"));

    // Without a registry (tests, tools) the dialog shows the standard pages.
    SettingsPageRegistry standard;
    if (!registry) {
        registerStandardSettingsPages(standard);
        registry = &standard;
    }
    const QVector<PreferencesSection> sections = preferencesSections(registry->pages());

    // ---- System / User tabs (centred, like Resolve's) ----
    m_groups = new QTabBar;
    m_groups->setObjectName(QStringLiteral("PreferencesGroups"));
    m_groups->setDocumentMode(true);
    m_groups->setDrawBase(false);
    m_groups->setExpanding(false);
    for (const QString& group : {QStringLiteral("system"), QStringLiteral("user")}) {
        const bool used = std::any_of(sections.cbegin(), sections.cend(),
            [&group](const PreferencesSection& s) { return s.group == group; });
        if (used) {
            m_groupIds.append(group);
            m_groups->addTab(groupTitle(group));
        }
    }
    auto* tabRow = new QHBoxLayout;
    tabRow->addStretch(1);
    tabRow->addWidget(m_groups);
    tabRow->addStretch(1);

    // ---- Section list | section pages ----
    m_sections = new QListWidget;
    m_sections->setObjectName(QStringLiteral("PreferencesSections"));
    m_sections->setFrameShape(QFrame::NoFrame);
    m_sections->setSpacing(metrics::kSpaceXs);
    // Not resizable, so at least as wide as its widest section name (also translated, or with
    // a larger font): never cut off, never a horizontal scroll bar (owner report, spec 23.20).
    textfit::fitListWidthToItems(m_sections, kSectionListWidth);
    m_stack = new QStackedWidget;
    for (const PreferencesSection& section : sections) {
        auto* content = new QWidget;
        content->setObjectName(QStringLiteral("PreferencesSection_") + section.id);
        auto* layout = new QVBoxLayout(content);
        layout->setContentsMargins(
            metrics::kSpaceXl, metrics::kSpaceL, metrics::kSpaceXl, metrics::kSpaceL);
        layout->setSpacing(metrics::kSpaceL);
        layout->addWidget(heading(section.title, kTitlePointDelta));
        for (const SettingsPageInfo& info : section.pages) {
            // Several pages in one section continue one list of settings (no group boxes:
            // their titles sat oddly in Breeze, owner feedback on alpha.1).
            SettingsPage* page = info.create(content);
            page->setObjectName(QStringLiteral("SettingsPage_") + info.id);
            page->setProperty(kPageId, info.id); // some pages name themselves differently
            alignForms(page);
            formtips::mirrorToLabels(page);
            layout->addWidget(page);
            m_pages.append(page);
        }
        layout->addStretch(1);
        auto* scroll = new PageScrollArea;
        scroll->setWidget(content);
        m_stack->addWidget(scroll);

        auto* item = new QListWidgetItem(section.title, m_sections);
        item->setData(kSectionRole, section.id);
        item->setData(kGroupRole, section.group);
    }
    connect(m_sections, &QListWidget::currentRowChanged, m_stack, &QStackedWidget::setCurrentIndex);
    connect(m_groups, &QTabBar::currentChanged, this, &PreferencesDialog::showGroup);

    auto* separator = new QFrame;
    separator->setFrameShape(QFrame::VLine);
    separator->setFrameShadow(QFrame::Sunken);
    auto* body = new QHBoxLayout;
    body->setSpacing(0);
    body->addWidget(m_sections);
    body->addWidget(separator);
    body->addWidget(m_stack, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Save)
        ->setToolTip(tr("Store these preferences and close. Changes marked as needing a "
                        "restart apply the next time Kinoklip starts."));
    buttons->button(QDialogButtonBox::Cancel)
        ->setToolTip(tr("Close without changing any preference."));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(
        metrics::kSpaceL, metrics::kSpaceM, metrics::kSpaceL, metrics::kSpaceL);
    layout->setSpacing(metrics::kSpaceM);
    layout->addLayout(tabRow);
    layout->addLayout(body, 1);
    layout->addWidget(buttons);

    // Resolve opens on the User tab (the settings people change most).
    const int userTab = int(m_groupIds.indexOf(QStringLiteral("user")));
    m_groups->setCurrentIndex(std::max(0, userTab));
    showGroup(m_groups->currentIndex());
    // Big enough for the widest and tallest section of both tabs (spec 73).
    dialogsizing::fit(this, kDialogSize);
}

void PreferencesDialog::showGroup(int group)
{
    const QString id = m_groupIds.value(group);
    int first = -1;
    for (int row = 0; row < m_sections->count(); ++row) {
        QListWidgetItem* item = m_sections->item(row);
        const bool inGroup = item->data(kGroupRole).toString() == id;
        item->setHidden(!inGroup);
        if (inGroup && first < 0)
            first = row;
    }
    const QListWidgetItem* current = m_sections->currentItem();
    if (!current || current->isHidden())
        m_sections->setCurrentRow(first);
}

bool PreferencesDialog::showSection(const QString& sectionId)
{
    for (int row = 0; row < m_sections->count(); ++row) {
        QListWidgetItem* item = m_sections->item(row);
        if (item->data(kSectionRole).toString() != sectionId)
            continue;
        m_groups->setCurrentIndex(int(m_groupIds.indexOf(item->data(kGroupRole).toString())));
        m_sections->setCurrentRow(row);
        return true;
    }
    return false;
}

bool PreferencesDialog::showSetting(const QString& key)
{
    const QString pageId = key.section(QLatin1Char('/'), 0, 0);
    const QString controlId = key.section(QLatin1Char('/'), 1);
    for (SettingsPage* page : std::as_const(m_pages)) {
        if (page->property(kPageId).toString() != pageId)
            continue;
        for (const SettingControl& control : settingControls(page)) {
            if (control.id != controlId)
                continue;
            for (int i = 0; i < m_stack->count(); ++i) {
                if (m_stack->widget(i)->isAncestorOf(page))
                    showSection(m_sections->item(i)->data(kSectionRole).toString());
            }
            m_target = control.widget;
            m_targetLabel = control.labelWidget;
            if (isVisible())
                revealSetting();
            return true;
        }
    }
    return false;
}

void PreferencesDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (m_target) // once the window has its size and the layout is done
        QTimer::singleShot(0, this, [this] { revealSetting(); });
}

void PreferencesDialog::revealSetting()
{
    QWidget* control = std::exchange(m_target, nullptr);
    auto* scroll = qobject_cast<QScrollArea*>(m_stack->currentWidget());
    if (!control || !scroll || !scroll->widget() || !scroll->widget()->isAncestorOf(control))
        return;
    QWidget* content = scroll->widget();
    content->layout()->activate();
    scroll->ensureWidgetVisible(control);
    control->setFocus(Qt::ShortcutFocusReason);
    QRect rect(control->mapTo(content, QPoint()), control->size());
    if (m_targetLabel && content->isAncestorOf(m_targetLabel))
        rect |= QRect(m_targetLabel->mapTo(content, QPoint()), m_targetLabel->size());
    auto* mark = new SettingMark(content);
    mark->setGeometry(rect.adjusted(-kMarkMargin, -kMarkMargin, kMarkMargin, kMarkMargin));
    mark->show();
    mark->raise();
    QTimer::singleShot(kMarkMs, mark, &QObject::deleteLater);
}

namespace {
QStringList& pendingRestarts()
{
    static QStringList settings;
    return settings;
}
} // namespace

void PreferencesDialog::restartNeededFor(const QString& setting)
{
    if (!pendingRestarts().contains(setting))
        pendingRestarts().append(setting);
}

void PreferencesDialog::apply()
{
    pendingRestarts().clear();
    for (SettingsPage* page : std::as_const(m_pages))
        page->apply();
    emit preferencesChanged();
    const QStringList restart = std::exchange(pendingRestarts(), {});
    if (!restart.isEmpty())
    {
        // Not blocking, and owned by the main window: Save closes this dialog right away.
        auto* box = new QMessageBox(QMessageBox::Information, tr("Restart Required"),
            tr("Restart Kinoklip to apply: %1.").arg(restart.join(QStringLiteral(", "))),
            QMessageBox::Ok, parentWidget());
        box->setObjectName(QStringLiteral("RestartRequired"));
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
    }
}

void PreferencesDialog::accept()
{
    apply();
    QDialog::accept();
}

} // namespace kk
