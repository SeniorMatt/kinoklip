// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/CloneToolDialog.h"

#include "core/Plural.h"
#include "platform/FileDialogs.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <thread>

namespace kk {

namespace {

constexpr char kDirKey[] = "mediaPage/cloneDir";

/// A list with its own add / remove buttons.
QWidget* listWithButtons(QListWidget* list, const QString& addFolder, const QString& addFile,
    const std::function<void()>& onFolder, const std::function<void()>& onFile)
{
    auto* box = new QWidget;
    auto* row = new QHBoxLayout(box);
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(list, 1);
    auto* buttons = new QVBoxLayout;
    auto* folder = new QPushButton(addFolder);
    folder->setObjectName(QStringLiteral("cloneAddFolder"));
    buttons->addWidget(folder);
    QObject::connect(folder, &QPushButton::clicked, box, onFolder);
    if (!addFile.isEmpty()) {
        auto* file = new QPushButton(addFile);
        file->setObjectName(QStringLiteral("cloneAddFile"));
        buttons->addWidget(file);
        QObject::connect(file, &QPushButton::clicked, box, onFile);
    }
    auto* remove = new QPushButton(QObject::tr("Remove"));
    buttons->addWidget(remove);
    QObject::connect(remove, &QPushButton::clicked, list, [list] {
        qDeleteAll(list->selectedItems());
    });
    buttons->addStretch(1);
    row->addLayout(buttons);
    return box;
}

} // namespace

CloneToolDialog::CloneToolDialog(QWidget* parent)
    : QDialog(parent)
{
    setObjectName(QStringLiteral("CloneToolDialog"));
    setWindowTitle(tr("Clone Tool"));
    resize(660, 700);
    auto* layout = new QVBoxLayout(this);

    auto* sourceGroup = new QGroupBox(tr("Source"));
    auto* sourceLayout = new QVBoxLayout(sourceGroup);
    m_sources = new QListWidget;
    m_sources->setObjectName(QStringLiteral("cloneSources"));
    m_sources->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_sources->setMaximumHeight(96);
    sourceLayout->addWidget(listWithButtons(
        m_sources, tr("Add Folder..."), tr("Add File..."),
        [this] {
            const QString dir = platform::getExistingDirectory(
                this, tr("Clone Tool: Source Folder"), QLatin1String(kDirKey));
            if (!dir.isEmpty())
                addSource(dir);
        },
        [this] {
            for (const QString& f : platform::getOpenFileNames(
                     this, tr("Clone Tool: Source Files"), QString(), QLatin1String(kDirKey)))
                addSource(f);
        }));
    layout->addWidget(sourceGroup);

    auto* destinationGroup = new QGroupBox(tr("Destination"));
    auto* destinationLayout = new QVBoxLayout(destinationGroup);
    m_destinations = new QListWidget;
    m_destinations->setObjectName(QStringLiteral("cloneDestinations"));
    m_destinations->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_destinations->setMaximumHeight(96);
    destinationLayout->addWidget(listWithButtons(m_destinations, tr("Add Folder..."), QString(),
        [this] {
            const QString dir = platform::getExistingDirectory(
                this, tr("Clone Tool: Destination Folder"), QLatin1String(kDirKey));
            if (!dir.isEmpty())
                addDestination(dir);
        },
        {}));
    layout->addWidget(destinationGroup);

    auto* form = new QFormLayout;
    m_checksum = new QComboBox;
    m_checksum->setObjectName(QStringLiteral("cloneChecksum"));
    for (clone::Checksum c : {clone::Checksum::Md5, clone::Checksum::Sha1, clone::Checksum::Sha256,
             clone::Checksum::Crc32, clone::Checksum::XxHash64, clone::Checksum::C4})
        m_checksum->addItem(clone::checksumName(c), int(c));
    form->addRow(tr("Checksum Type"), m_checksum);
    m_verify = new QCheckBox(tr("Verify copies after cloning"));
    m_verify->setObjectName(QStringLiteral("cloneVerify"));
    m_verify->setChecked(true);
    form->addRow(QString(), m_verify);
    m_mhl = new QCheckBox(tr("Write ASC MHL history (ascmhl folder)"));
    m_mhl->setObjectName(QStringLiteral("cloneMhl"));
    m_mhl->setToolTip(tr("ASC MHL needs xxHash64, MD5, SHA-1 or C4; its copies are always verified"));
    form->addRow(QString(), m_mhl);
    layout->addLayout(form);
    connect(m_mhl, &QCheckBox::toggled, this, [this](bool on) {
        if (on && !clone::usableInMhl(clone::Checksum(m_checksum->currentData().toInt())))
            m_checksum->setCurrentIndex(m_checksum->findData(int(clone::Checksum::XxHash64)));
        m_verify->setEnabled(!on);
        if (on)
            m_verify->setChecked(true);
    });
    connect(m_checksum, &QComboBox::currentIndexChanged, this, [this] {
        if (!clone::usableInMhl(clone::Checksum(m_checksum->currentData().toInt())))
            m_mhl->setChecked(false);
    });

    auto* queueGroup = new QGroupBox(tr("Queue"));
    auto* queueRow = new QHBoxLayout(queueGroup);
    m_jobs = new QTreeWidget;
    m_jobs->setObjectName(QStringLiteral("cloneQueue"));
    m_jobs->setColumnCount(2);
    m_jobs->setHeaderLabels({tr("Job"), tr("Status")});
    m_jobs->setRootIsDecorated(false);
    m_jobs->header()->setStretchLastSection(false);
    m_jobs->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_jobs->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_jobs->setMinimumHeight(70);
    queueRow->addWidget(m_jobs, 1);
    auto* queueButtons = new QVBoxLayout;
    m_remove = new QPushButton(tr("Remove"));
    m_remove->setObjectName(QStringLiteral("cloneRemoveJob"));
    auto* verifyButton = new QPushButton(tr("Verify ASC MHL..."));
    verifyButton->setObjectName(QStringLiteral("cloneVerifyMhl"));
    queueButtons->addWidget(m_remove);
    queueButtons->addWidget(verifyButton);
    queueButtons->addStretch(1);
    queueRow->addLayout(queueButtons);
    layout->addWidget(queueGroup, 1);

    m_progress = new QProgressBar;
    m_progress->setRange(0, 1000);
    m_progress->setValue(0);
    layout->addWidget(m_progress);
    m_log = new QPlainTextEdit;
    m_log->setObjectName(QStringLiteral("cloneLog"));
    m_log->setReadOnly(true);
    m_log->setMinimumHeight(60);
    layout->addWidget(m_log, 1);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    m_add = new QPushButton(tr("Add to Queue"));
    m_add->setObjectName(QStringLiteral("cloneAddJob"));
    m_clone = new QPushButton(tr("Clone"));
    m_clone->setObjectName(QStringLiteral("cloneStart"));
    m_pause = new QPushButton(tr("Pause"));
    m_pause->setObjectName(QStringLiteral("clonePause"));
    m_cancel = new QPushButton(tr("Cancel"));
    m_cancel->setObjectName(QStringLiteral("cloneCancel"));
    auto* close = new QPushButton(tr("Close"));
    for (QPushButton* b : {m_add, m_clone, m_pause, m_cancel, close})
        buttons->addWidget(b);
    layout->addLayout(buttons);

    connect(m_add, &QPushButton::clicked, this, [this] { addToQueue(); });
    connect(m_clone, &QPushButton::clicked, this, [this] { start(); });
    connect(m_pause, &QPushButton::clicked, this, [this] { setPaused(!paused()); });
    connect(m_cancel, &QPushButton::clicked, this, [this] { cancel(); });
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(m_remove, &QPushButton::clicked, this, [this] {
        removeJob(m_jobs->indexOfTopLevelItem(m_jobs->currentItem()));
    });
    connect(verifyButton, &QPushButton::clicked, this, [this] {
        const QString dir = platform::getExistingDirectory(
            this, tr("Clone Tool: Folder to Verify"), QLatin1String(kDirKey));
        if (!dir.isEmpty())
            verifyMhl(dir);
    });
    connect(m_jobs, &QTreeWidget::currentItemChanged, this, [this] {
        showLog();
        updateButtons();
    });
    m_poll = new QTimer(this);
    m_poll->setInterval(100);
    connect(m_poll, &QTimer::timeout, this, &CloneToolDialog::pollJob);
    updateButtons();
    for (QListWidget* list : {m_sources, m_destinations})
        connect(list->model(), &QAbstractItemModel::rowsRemoved, this,
            &CloneToolDialog::updateButtons);
}

CloneToolDialog::~CloneToolDialog()
{
    if (m_future.valid()) {
        m_cancelled = true;
        m_future.wait(); // the worker reads our atomics
    }
}

void CloneToolDialog::addSource(const QString& path)
{
    for (int i = 0; i < m_sources->count(); ++i)
        if (m_sources->item(i)->text() == path)
            return;
    m_sources->addItem(path);
    updateButtons();
}

void CloneToolDialog::addDestination(const QString& path)
{
    for (int i = 0; i < m_destinations->count(); ++i)
        if (m_destinations->item(i)->text() == path)
            return;
    m_destinations->addItem(path);
    updateButtons();
}

clone::Job CloneToolDialog::job() const
{
    clone::Job j;
    for (int i = 0; i < m_sources->count(); ++i)
        j.sources << m_sources->item(i)->text();
    for (int i = 0; i < m_destinations->count(); ++i)
        j.destinations << m_destinations->item(i)->text();
    j.checksum = clone::Checksum(m_checksum->currentData().toInt());
    j.verify = m_verify->isChecked();
    j.mhl = m_mhl->isChecked();
    return j;
}

bool CloneToolDialog::formComplete() const
{
    return m_sources->count() > 0 && m_destinations->count() > 0;
}

bool CloneToolDialog::addToQueue()
{
    if (!formComplete()) {
        m_log->setPlainText(tr("Add a source and a destination first."));
        return false;
    }
    m_queue.append({job(), {}, State::Waiting, {}});
    m_sources->clear();
    updateQueue();
    updateButtons();
    return true;
}

void CloneToolDialog::verifyMhl(const QString& folder)
{
    m_queue.append({{}, folder, State::Waiting, {}});
    updateQueue();
    if (!running())
        runNext();
}

bool CloneToolDialog::start()
{
    if (running())
        return false;
    if (formComplete())
        m_queue.append({job(), {}, State::Waiting, {}});
    if (runNext())
        return true;
    m_log->setPlainText(tr("Add a source and a destination first."));
    return false;
}

bool CloneToolDialog::runNext()
{
    if (running())
        return false;
    m_current = -1;
    for (int i = 0; i < m_queue.size() && m_current < 0; ++i)
        if (m_queue.at(i).state == State::Waiting)
            m_current = i;
    if (m_current < 0)
        return false;
    const Entry entry = m_queue.at(m_current);
    m_queue[m_current].state = State::Running;
    m_done = 0;
    m_total = 1;
    m_cancelled = false;
    m_paused = false;
    m_progress->setValue(0);
    m_future = std::async(std::launch::async, [this, entry] {
        auto progress = [this](qint64 done, qint64 total) {
            m_done = done;
            m_total = std::max<qint64>(total, 1);
            while (m_paused.load() && !m_cancelled.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            return !m_cancelled.load();
        };
        Outcome out;
        if (entry.checkFolder.isEmpty())
            out.result = clone::run(entry.job, progress);
        else
            out.report = mhl::verify(entry.checkFolder, progress);
        return out;
    });
    m_poll->start();
    updateQueue();
    m_jobs->setCurrentItem(m_jobs->topLevelItem(m_current));
    showLog();
    updateButtons();
    return true;
}

void CloneToolDialog::cancel()
{
    m_cancelled = true;
}

void CloneToolDialog::setPaused(bool paused)
{
    m_paused = paused && running();
    updateQueue();
    updateButtons();
}

void CloneToolDialog::removeJob(int index)
{
    if (index < 0 || index >= m_queue.size() || (running() && index == m_current))
        return;
    m_queue.removeAt(index);
    if (running() && index < m_current)
        --m_current;
    updateQueue();
    showLog();
    updateButtons();
}

void CloneToolDialog::pollJob()
{
    const int permille = int(1000 * m_done.load() / std::max<qint64>(m_total.load(), 1));
    m_progress->setValue(permille);
    if (!m_future.valid()
        || m_future.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        updateQueue();
        return;
    }
    m_poll->stop();
    Outcome out = m_future.get();
    m_future = {};
    m_paused = false;
    Entry& entry = m_queue[m_current];
    QString text;
    bool ok = false;
    bool cancelled = false;
    if (entry.checkFolder.isEmpty()) {
        m_result = out.result;
        ok = m_result.ok;
        cancelled = m_result.cancelled;
        if (cancelled)
            text = tr("Cancelled.");
        else if (!m_result.error.isEmpty())
            text = m_result.error;
        else if (ok)
            text = plural(m_result.files, tr("Cloned %n file; every copy matches its source."),
                tr("Cloned %n files; every copy matches its source."));
        else
            text = tr("Cloned with problems:");
        if (!ok && !m_result.failures.isEmpty())
            text += QLatin1Char('\n') + m_result.failures.join(QLatin1Char('\n'));
    } else {
        m_report = out.report;
        ok = m_report.ok;
        cancelled = m_report.cancelled;
        if (cancelled)
            text = tr("Cancelled.");
        else if (ok)
            text = plural(m_report.checked, tr("Verified %n file; it matches the history."),
                tr("Verified %n files; all match the history."));
        else
            text = tr("Verified with problems:") + QLatin1Char('\n')
                + m_report.failures.join(QLatin1Char('\n'));
        if (!cancelled && !m_report.newFiles.isEmpty())
            text += QLatin1Char('\n') + tr("Not in the history:") + QLatin1Char('\n')
                + m_report.newFiles.join(QLatin1Char('\n'));
    }
    entry.state = cancelled ? State::Cancelled : ok ? State::Done : State::Failed;
    entry.log = text;
    if (ok)
        m_progress->setValue(1000);
    updateQueue();
    m_jobs->setCurrentItem(m_jobs->topLevelItem(m_current));
    showLog();
    if (!runNext())
        updateButtons();
    emit cloneFinished(ok);
}

void CloneToolDialog::updateQueue()
{
    while (m_jobs->topLevelItemCount() > m_queue.size())
        delete m_jobs->takeTopLevelItem(m_jobs->topLevelItemCount() - 1);
    while (m_jobs->topLevelItemCount() < m_queue.size())
        new QTreeWidgetItem(m_jobs);
    auto names = [](const QStringList& paths) {
        QStringList out;
        for (const QString& p : paths)
            out << QFileInfo(p).fileName();
        return out.join(QStringLiteral(", "));
    };
    for (int i = 0; i < m_queue.size(); ++i) {
        const Entry& e = m_queue.at(i);
        const QString name = e.checkFolder.isEmpty()
            ? names(e.job.sources) + QStringLiteral(" → ") + names(e.job.destinations)
            : tr("Verify %1").arg(QFileInfo(e.checkFolder).fileName());
        QString status;
        switch (e.state) {
        case State::Waiting:
            status = tr("Waiting");
            break;
        case State::Running: {
            const int percent = int(100 * m_done.load() / std::max<qint64>(m_total.load(), 1));
            status = (paused() ? tr("Paused %1%") : tr("Running %1%")).arg(percent);
            break;
        }
        case State::Done:
            status = tr("Done");
            break;
        case State::Failed:
            status = tr("Failed");
            break;
        case State::Cancelled:
            status = tr("Cancelled");
            break;
        }
        QTreeWidgetItem* item = m_jobs->topLevelItem(i);
        item->setText(0, name);
        item->setToolTip(0, e.checkFolder.isEmpty()
                ? (e.job.sources + e.job.destinations).join(QLatin1Char('\n'))
                : e.checkFolder);
        item->setText(1, status);
    }
}

void CloneToolDialog::showLog()
{
    const int i = m_jobs->indexOfTopLevelItem(m_jobs->currentItem());
    m_log->setPlainText(i >= 0 && i < m_queue.size() ? m_queue.at(i).log : QString());
}

void CloneToolDialog::updateButtons()
{
    const bool busy = running();
    const bool waiting = std::any_of(m_queue.cbegin(), m_queue.cend(),
        [](const Entry& e) { return e.state == State::Waiting; });
    const int selected = m_jobs->indexOfTopLevelItem(m_jobs->currentItem());
    m_add->setEnabled(formComplete());
    m_remove->setEnabled(selected >= 0 && !(busy && selected == m_current));
    m_clone->setEnabled(!busy && (formComplete() || waiting));
    m_pause->setEnabled(busy);
    m_pause->setText(paused() ? tr("Resume") : tr("Pause"));
    m_cancel->setEnabled(busy);
}

} // namespace kk
