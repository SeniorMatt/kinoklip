// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/dialogs/AiModelDialog.h"

#include "aiframes/FrameModels.h"
#include "aiframes/FrameService.h"

#include "reframe/SubjectDetector.h"

#include "magicmask/MagicMaskModels.h"
#include "stems/Stems.h"
#include "removal/FillModel.h"
#include "transcribe/WhisperModels.h"
#include "matting/MatteService.h"
#include "ui/common/DialogSizing.h"
#include "ui/common/SettingsPages.h"
#include "ui/help/Guide.h"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>

namespace kk {

namespace {

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::AiModelDialog", text);
}

QString link(const QUrl& url)
{
    return QStringLiteral("<a href=\"%1\">%1</a>").arg(url.toString().toHtmlEscaped());
}

QString infoHtml(const matting::ModelInfo& m)
{
    return QStringLiteral("<p><b>%1</b></p><p>%2</p><table cellspacing=\"4\">"
                          "<tr><td>%3</td><td>%4</td></tr>"
                          "<tr><td>%5</td><td>%6 (%7)</td></tr>"
                          "<tr><td>%8</td><td>%9</td></tr></table>"
                          "%11<p>%10</p>")
        .arg(m.name.toHtmlEscaped(), m.description.toHtmlEscaped(), tr("Download size:"),
            matting::sizeText(m.sizeBytes), tr("Licence:"), m.licence.toHtmlEscaped(),
            link(m.licenceUrl), tr("Source:"), link(m.sourceUrl),
            tr("The file is downloaded once, only now because you asked, from the project's "
               "official "
               "release page over HTTPS, and checked against a checksum. It is used on this "
               "computer "
               "only: nothing is uploaded and no account is needed. You can remove it again in "
               "Preferences."),
            m.memoryNote.isEmpty() ? QString()
                                   : QStringLiteral("<p>%1</p>").arg(m.memoryNote.toHtmlEscaped()));
}

} // namespace

ModelDownloadDialog::ModelDownloadDialog(
    const matting::ModelInfo& model, QWidget* parent, const matting::ModelInfo* also)
    : QDialog(parent)
    , m_model(model)
{
    if (also && !matting::isInstalled(*also))
        m_more = {*also};
    setObjectName(QStringLiteral("ModelDownloadDialog"));
    setWindowTitle(tr("Download AI Model"));
    auto* layout = new QVBoxLayout(this);
    auto* badge = new QLabel(tr("AI tool"));
    badge->setObjectName(QStringLiteral("AiBadge"));
    layout->addWidget(badge);
    QString html = infoHtml(model);
    if (!m_more.isEmpty())
        html += QStringLiteral("<hr>") + infoHtml(m_more.first())
            + QStringLiteral("<p>%1</p>").arg(tr("Both files are downloaded together."));
    m_info = new QLabel(html);
    m_info->setObjectName(QStringLiteral("ModelInfo"));
    m_info->setWordWrap(true);
    m_info->setTextFormat(Qt::RichText);
    m_info->setTextInteractionFlags(Qt::TextBrowserInteraction);
    m_info->setOpenExternalLinks(false);
    connect(m_info, &QLabel::linkActivated, this,
        [this](const QString& url) { guide::openUrl(QUrl(url), this); });
    m_info->setMinimumWidth(460);
    layout->addWidget(m_info);
    m_progress = new QProgressBar;
    m_progress->setObjectName(QStringLiteral("ModelProgress"));
    m_progress->setRange(0, 1000);
    m_progress->hide();
    layout->addWidget(m_progress);
    m_message = new QLabel;
    m_message->setObjectName(QStringLiteral("ModelMessage"));
    m_message->setWordWrap(true);
    layout->addWidget(m_message);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    m_download = new QPushButton(tr("Download"));
    m_download->setObjectName(QStringLiteral("ModelDownload"));
    m_download->setDefault(true);
    m_cancel = new QPushButton(tr("Cancel"));
    m_cancel->setObjectName(QStringLiteral("ModelCancel"));
    buttons->addWidget(m_download);
    buttons->addWidget(m_cancel);
    layout->addLayout(buttons);
    connect(m_download, &QPushButton::clicked, this, &ModelDownloadDialog::startDownload);
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        if (m_job && m_job->isRunning())
            m_job->cancel();
        else
            reject();
    });
    dialogsizing::fit(this);
}

QString ModelDownloadDialog::infoText() const
{
    return m_info->text();
}

void ModelDownloadDialog::startDownload()
{
    if (m_job && m_job->isRunning())
        return;
    delete m_job;
    const matting::ModelInfo& current = m_next >= 0 ? m_more.at(m_next) : m_model;
    m_job = new matting::ModelDownload(current, this);
    connect(m_job, &matting::ModelDownload::progress, this, [this](qint64 got, qint64 total) {
        m_progress->setValue(total > 0 ? int(got * 1000 / total) : 0);
        m_message->setText(
            tr("Downloading... %1 of %2").arg(matting::sizeText(got), matting::sizeText(total)));
    });
    connect(m_job, &matting::ModelDownload::finished, this, &ModelDownloadDialog::onFinished);
    m_progress->setValue(0);
    m_progress->show();
    m_download->setEnabled(false);
    m_message->setText(tr("Starting the download..."));
    m_job->start();
}

void ModelDownloadDialog::onFinished(bool ok, const QString& message)
{
    qsizetype next = m_next + 1;
    while (next < m_more.size() && matting::isInstalled(m_more.at(next)))
        ++next;
    if (ok && next < m_more.size()) {
        m_next = next; // the companion file follows without another click
        m_download->setEnabled(true);
        startDownload();
        return;
    }
    m_progress->hide();
    m_download->setEnabled(!ok);
    m_message->setText(message);
    if (ok) {
        matting::MatteService::instance().unload();
        accept();
    }
}

bool ModelDownloadDialog::run(QWidget* parent)
{
    return run(parent, matting::defaultModel());
}

bool ModelDownloadDialog::run(
    QWidget* parent, const matting::ModelInfo& model, const matting::ModelInfo* also)
{
    ModelDownloadDialog dialog(model, parent, also);
    dialog.exec();
    return matting::isInstalled(model) && (!also || matting::isInstalled(*also));
}

bool ModelDownloadDialog::runSet(
    QWidget* parent, const matting::ModelInfo& summary, const QVector<matting::ModelInfo>& files)
{
    QVector<matting::ModelInfo> missing;
    for (const matting::ModelInfo& m : files)
        if (!matting::isInstalled(m))
            missing.push_back(m);
    if (missing.isEmpty())
        return true;
    ModelDownloadDialog dialog(missing.first(), parent);
    dialog.m_more = missing.mid(1);
    dialog.m_info->setText(infoHtml(summary));
    dialogsizing::fit(&dialog);
    dialog.exec();
    return std::all_of(files.begin(), files.end(), matting::isInstalled);
}

// ---- Preferences > System > AI Models ----

namespace {

class AiModelsPage final : public SettingsPage
{
public:
    explicit AiModelsPage(QWidget* parent)
        : SettingsPage(parent)
    {
        auto* layout = new QVBoxLayout(this);
        m_status = new QLabel;
        m_status->setObjectName(QStringLiteral("AiModelStatus"));
        m_status->setWordWrap(true);
        m_status->setTextFormat(Qt::RichText);
        m_status->setTextInteractionFlags(Qt::TextBrowserInteraction);
        connect(m_status, &QLabel::linkActivated, this,
            [this](const QString& url) { guide::openUrl(QUrl(url), this); });
        layout->addWidget(m_status);
        auto makeRow = [this, layout](const matting::ModelInfo& model, const QString& suffix,
                           QPushButton*& download, QPushButton*& remove) {
            auto* row = new QHBoxLayout;
            download = new QPushButton(tr("Download %1...").arg(model.name));
            download->setObjectName(QStringLiteral("Ai%1ModelDownload").arg(suffix));
            download->setToolTip(tr("Download the %1 model to this computer. It is only "
                                    "downloaded when you ask, and Background Removal needs "
                                    "it.").arg(model.name));
            remove = new QPushButton(tr("Remove %1").arg(model.name));
            remove->setToolTip(tr("Delete the downloaded %1 model to free its disk space. "
                                  "Download it again to use it.").arg(model.name));
            remove->setObjectName(QStringLiteral("Ai%1ModelRemove").arg(suffix));
            row->addWidget(download);
            row->addWidget(remove);
            row->addStretch(1);
            layout->addLayout(row);
            connect(download, &QPushButton::clicked, this, [this, &model] {
                ModelDownloadDialog::run(this, model);
                refresh();
            });
            connect(remove, &QPushButton::clicked, this, [this, &model] {
                if (QMessageBox::question(this, tr("Remove Model"),
                        tr("Remove the downloaded model (%1)? Background Removal with it stops "
                           "working until it is downloaded again.")
                            .arg(matting::sizeText(matting::installedBytes(model))))
                    != QMessageBox::Yes)
                    return;
                matting::MatteService::instance().unload();
                matting::removeModel(model);
                refresh();
            });
        };
        makeRow(matting::defaultModel(), QString(), m_download, m_remove);
        makeRow(matting::imageModel(), QStringLiteral("Image"), m_downloadImage, m_removeImage);
        // Smart Reframe's optional subject detector (spec 300).
        {
            auto* row = new QHBoxLayout;
            m_downloadReframe = new QPushButton(tr("Download Smart Reframe Model..."));
            m_downloadReframe->setObjectName(QStringLiteral("AiReframeModelDownload"));
            m_downloadReframe->setToolTip(tr("Download the model that finds people and animals "
                                             "for Smart Reframe."));
            m_removeReframe = new QPushButton(tr("Remove Smart Reframe Model"));
            m_removeReframe->setObjectName(QStringLiteral("AiReframeModelRemove"));
            m_removeReframe->setToolTip(tr("Delete the downloaded Smart Reframe model to free its "
                                           "disk space."));
            row->addWidget(m_downloadReframe);
            row->addWidget(m_removeReframe);
            row->addStretch(1);
            layout->addLayout(row);
            connect(m_downloadReframe, &QPushButton::clicked, this, [this] {
                ModelDownloadDialog::run(this, reframe::detectorModel());
                refresh();
            });
            connect(m_removeReframe, &QPushButton::clicked, this, [this] {
                matting::removeModel(reframe::detectorModel());
                refresh();
            });
        }
        // Magic Mask (spec 226): two files, handled together.
        {
            auto* row = new QHBoxLayout;
            m_downloadMagic = new QPushButton(tr("Download Magic Mask Models..."));
            m_downloadMagic->setObjectName(QStringLiteral("AiMagicModelDownload"));
            m_downloadMagic->setToolTip(tr("Download the two MobileSAM files Magic Mask needs. "
                                           "They are only downloaded when you ask."));
            m_removeMagic = new QPushButton(tr("Remove Magic Mask Models"));
            m_removeMagic->setObjectName(QStringLiteral("AiMagicModelRemove"));
            m_removeMagic->setToolTip(tr("Delete the downloaded Magic Mask models to free their "
                                         "disk space."));
            row->addWidget(m_downloadMagic);
            row->addWidget(m_removeMagic);
            row->addStretch(1);
            layout->addLayout(row);
            connect(m_downloadMagic, &QPushButton::clicked, this, [this] {
                for (const matting::ModelInfo* m :
                    {&magicmask::encoderModel(), &magicmask::decoderModel()}) {
                    if (!matting::isInstalled(*m) && !ModelDownloadDialog::run(this, *m))
                        break;
                }
                refresh();
            });
            connect(m_removeMagic, &QPushButton::clicked, this, [this] {
                if (QMessageBox::question(this, tr("Remove Models"),
                        tr("Remove the downloaded Magic Mask models? Magic Mask stops working "
                           "until they are downloaded again."))
                    != QMessageBox::Yes)
                    return;
                matting::removeModel(magicmask::encoderModel());
                matting::removeModel(magicmask::decoderModel());
                refresh();
            });
        }
        // SAM 2.1 for Magic Mask (spec 353) and the AI fill of Object Removal (spec 354).
        auto addSet = [this, layout](const matting::ModelInfo& summary,
                          const QVector<matting::ModelInfo>& files, const QString& prefix,
                          QPushButton*& download, QPushButton*& remove) {
            auto* row = new QHBoxLayout;
            download = new QPushButton(tr("Download %1...").arg(summary.name));
            download->setObjectName(prefix + QStringLiteral("Download"));
            download->setToolTip(tr("Download the %1 model to this computer. It is only "
                                    "downloaded when you ask.").arg(summary.name));
            remove = new QPushButton(tr("Remove %1").arg(summary.name));
            remove->setObjectName(prefix + QStringLiteral("Remove"));
            remove->setToolTip(tr("Delete the downloaded %1 model to free its disk space.")
                                   .arg(summary.name));
            row->addWidget(download);
            row->addWidget(remove);
            row->addStretch(1);
            layout->addLayout(row);
            connect(download, &QPushButton::clicked, this, [this, summary, files] {
                ModelDownloadDialog::runSet(this, summary, files);
                refresh();
            });
            connect(remove, &QPushButton::clicked, this, [this, summary, files] {
                if (QMessageBox::question(this, tr("Remove Model"),
                        tr("Remove the downloaded %1 model?").arg(summary.name))
                    != QMessageBox::Yes)
                    return;
                for (const matting::ModelInfo& m : files)
                    matting::removeModel(m);
                refresh();
            });
        };
        addSet(magicmask::sam2Summary(), magicmask::sam2Models(), QStringLiteral("AiSam2"),
            m_downloadSam2, m_removeSam2);
        addSet(removal::fillModel(), {removal::fillModel()}, QStringLiteral("AiFill"),
            m_downloadFill, m_removeFill);
        // Depth Map, Rack Focus, Relight and the Color page's Depth Range (spec 382).
        addSet(matting::depthModel(), {matting::depthModel()}, QStringLiteral("AiDepth"),
            m_downloadDepth, m_removeDepth);
        // Separate Stems (spec 390).
        addSet(stems::model(), {stems::model()}, QStringLiteral("AiStems"), m_downloadStems,
            m_removeStems);
        // Subtitles from audio: one download / remove pair per speech model.
        for (const matting::ModelInfo& model : transcribe::whisperModels()) {
            auto* row = new QHBoxLayout;
            auto* download = new QPushButton(tr("Download %1...").arg(model.name));
            download->setObjectName(QStringLiteral("AiSpeechDownload_%1").arg(model.id));
            download->setToolTip(tr("Download the %1 model to this computer. It is only "
                                    "downloaded when you ask, and Create Subtitles from Audio "
                                    "needs one.").arg(model.name));
            auto* remove = new QPushButton(tr("Remove %1").arg(model.name));
            remove->setObjectName(QStringLiteral("AiSpeechRemove_%1").arg(model.id));
            remove->setToolTip(tr("Delete the downloaded %1 model to free its disk space.")
                                   .arg(model.name));
            row->addWidget(download);
            row->addWidget(remove);
            row->addStretch(1);
            layout->addLayout(row);
            connect(download, &QPushButton::clicked, this, [this, &model] {
                ModelDownloadDialog::run(this, model);
                refresh();
            });
            connect(remove, &QPushButton::clicked, this, [this, &model] {
                if (QMessageBox::question(this, tr("Remove Model"),
                        tr("Remove the downloaded model (%1)? Create Subtitles from Audio "
                           "stops working with it until it is downloaded again.")
                            .arg(matting::sizeText(matting::installedBytes(model))))
                    != QMessageBox::Yes)
                    return;
                matting::removeModel(model);
                refresh();
            });
        }
        // Speed Warp and Super Scale (spec 383).
        for (const auto model :
            {aiframes::FrameModel::SpeedWarp, aiframes::FrameModel::SuperScale}) {
            const matting::ModelInfo& info = aiframes::frameModel(model);
            const bool warp = model == aiframes::FrameModel::SpeedWarp;
            const QString suffix = warp ? QStringLiteral("Warp") : QStringLiteral("Scale");
            auto* row = new QHBoxLayout;
            auto* download = new QPushButton(tr("Download %1...").arg(info.name));
            download->setObjectName(QStringLiteral("Ai%1ModelDownload").arg(suffix));
            download->setToolTip(info.description);
            auto* remove = new QPushButton(tr("Remove %1").arg(info.name));
            remove->setObjectName(QStringLiteral("Ai%1ModelRemove").arg(suffix));
            remove->setToolTip(tr("Delete the downloaded %1 model to free its disk space. "
                                  "Download it again to use it.").arg(info.name));
            row->addWidget(download);
            row->addWidget(remove);
            row->addStretch(1);
            layout->addLayout(row);
            connect(download, &QPushButton::clicked, this, [this, &info] {
                ModelDownloadDialog::run(this, info);
                aiframes::FrameService::instance().unload();
                refresh();
            });
            connect(remove, &QPushButton::clicked, this, [this, &info] {
                aiframes::FrameService::instance().unload();
                matting::removeModel(info);
                refresh();
            });
            (warp ? m_downloadWarp : m_downloadScale) = download;
            (warp ? m_removeWarp : m_removeScale) = remove;
        }
        m_clearFrames = new QPushButton(tr("Clear AI Picture Cache"));
        m_clearFrames->setObjectName(QStringLiteral("AiFrameClear"));
        m_clearFrames->setToolTip(tr("Delete the saved Speed Warp and Super Scale pictures. They "
                                     "are made again when needed."));
        layout->addWidget(m_clearFrames);
        connect(m_clearFrames, &QPushButton::clicked, this, [this] {
            aiframes::FrameService::instance().clearCache();
            refresh();
        });
        m_clear = new QPushButton(tr("Clear Matte Cache"));
        m_clear->setObjectName(QStringLiteral("AiMatteClear"));
        m_clear->setToolTip(tr("Delete the saved cut-outs. A clip is cut out again the next "
                               "time you remove its background."));
        layout->addWidget(m_clear);
        m_cache = new QLabel;
        m_cache->setObjectName(QStringLiteral("AiMatteCache"));
        m_cache->setWordWrap(true);
        layout->addWidget(m_cache);
        layout->addStretch(1);
        connect(m_clear, &QPushButton::clicked, this, [this] {
            matting::MatteService::instance().unload();
            matting::MatteService::instance().cache().clear();
            refresh();
        });
        refresh();
    }

    void apply() override { }

private:
    void refresh()
    {
        const auto status = matting::MatteService::instance().status();
        QString text = QStringLiteral("<p><b>%1</b> (%2)</p><p>%3</p>")
                           .arg(tr("AI tool: Background Removal"), tr("optional"),
                               tr("Cuts a subject out of the footage with a model that runs on "
                                  "this computer. The models are not part of Kinoklip: each is "
                                  "downloaded only when you ask. The people model is for video; "
                                  "the any-subject model is for still pictures."));
        for (const matting::ModelInfo* m : {&matting::defaultModel(), &matting::imageModel()}) {
            text += QStringLiteral("<p>%1 %2<br>%3 %4, %5 %6<br>%7 %8<br>%9 %10</p>")
                        .arg(tr("Model:"), m->name.toHtmlEscaped(), tr("Size:"),
                            matting::sizeText(m->sizeBytes), tr("Licence:"),
                            m->licence.toHtmlEscaped(), tr("Source:"), link(m->sourceUrl),
                            tr("Model file:"),
                            matting::isInstalled(*m)
                                ? tr("installed (%1)")
                                      .arg(matting::sizeText(matting::installedBytes(*m)))
                                : tr("not installed"));
            if (!m->memoryNote.isEmpty())
                text += QStringLiteral("<p>%1</p>").arg(m->memoryNote.toHtmlEscaped());
        }
        {
            const matting::ModelInfo& m = reframe::detectorModel();
            text += QStringLiteral("<p><b>%1</b> (%2)</p><p>%3</p>")
                        .arg(tr("AI tool: Smart Reframe"), tr("optional"),
                            m.description.toHtmlEscaped());
            text += QStringLiteral("<p>%1 %2<br>%3 %4, %5 %6<br>%7 %8<br>%9 %10</p>")
                        .arg(tr("Model:"), m.name.toHtmlEscaped(), tr("Size:"),
                            matting::sizeText(m.sizeBytes), tr("Licence:"),
                            m.licence.toHtmlEscaped(), tr("Source:"), link(m.sourceUrl),
                            tr("Model file:"),
                            matting::isInstalled(m)
                                ? tr("installed (%1)")
                                      .arg(matting::sizeText(matting::installedBytes(m)))
                                : tr("not installed"));
        }
        for (const auto model :
            {aiframes::FrameModel::SpeedWarp, aiframes::FrameModel::SuperScale}) {
            const matting::ModelInfo& m = aiframes::frameModel(model);
            text += QStringLiteral("<p><b>%1</b> (%2)</p><p>%3</p>")
                        .arg(model == aiframes::FrameModel::SpeedWarp ? tr("AI tool: Speed Warp")
                                                                      : tr("AI tool: Super Scale"),
                            tr("optional"), m.description.toHtmlEscaped());
            text += QStringLiteral("<p>%1 %2<br>%3 %4, %5 %6<br>%7 %8<br>%9 %10</p>")
                        .arg(tr("Model:"), m.name.toHtmlEscaped(), tr("Size:"),
                            matting::sizeText(m.sizeBytes), tr("Licence:"),
                            m.licence.toHtmlEscaped(), tr("Source:"), link(m.sourceUrl),
                            tr("Model file:"),
                            matting::isInstalled(m)
                                ? tr("installed (%1)")
                                      .arg(matting::sizeText(matting::installedBytes(m)))
                                : tr("not installed"));
        }
        text += QStringLiteral("<p><b>%1</b> (%2)</p><p>%3</p>")
                    .arg(tr("AI tool: Magic Mask"), tr("optional"),
                        tr("Outlines a person or object that you click on and follows it through "
                           "the clip, with a model that runs on this computer (two files)."));
        for (const matting::ModelInfo* m : {&magicmask::encoderModel(), &magicmask::decoderModel()})
            text += QStringLiteral("<p>%1 %2<br>%3 %4, %5 %6<br>%7 %8<br>%9 %10</p>")
                        .arg(tr("Model:"), m->name.toHtmlEscaped(), tr("Size:"),
                            matting::sizeText(m->sizeBytes), tr("Licence:"),
                            m->licence.toHtmlEscaped(), tr("Source:"), link(m->sourceUrl),
                            tr("Model file:"),
                            matting::isInstalled(*m)
                                ? tr("installed (%1)")
                                      .arg(matting::sizeText(matting::installedBytes(*m)))
                                : tr("not installed"));
        auto facts = [](const matting::ModelInfo& m, bool installed) {
            return QStringLiteral("<p>%1 %2<br>%3 %4, %5 %6<br>%7 %8<br>%9</p>")
                .arg(tr("Model:"), m.name.toHtmlEscaped(), tr("Size:"),
                    matting::sizeText(m.sizeBytes), tr("Licence:"), m.licence.toHtmlEscaped(),
                    tr("Source:"), link(m.sourceUrl),
                    installed ? tr("installed") : tr("not installed"));
        };
        text += facts(magicmask::sam2Summary(), magicmask::sam2Installed());
        text += QStringLiteral("<p><b>%1</b> (%2)</p><p>%3</p>")
                    .arg(tr("AI tool: Object Removal fill"), tr("optional"),
                        removal::fillModel().description.toHtmlEscaped());
        text += facts(removal::fillModel(), matting::isInstalled(removal::fillModel()));
        text += QStringLiteral("<p><b>%1</b> (%2)</p><p>%3</p>")
                    .arg(tr("AI tool: Depth Map, Rack Focus and Relight"), tr("optional"),
                        matting::depthModel().description.toHtmlEscaped());
        text += facts(matting::depthModel(), matting::isInstalled(matting::depthModel()));
        text += QStringLiteral("<p><b>%1</b><br>%2</p>")
                    .arg(stems::model().name.toHtmlEscaped(),
                        stems::model().description.toHtmlEscaped());
        text += facts(stems::model(), matting::isInstalled(stems::model()));
        text += QStringLiteral("<p><b>%1</b> (%2)</p><p>%3</p>")
                    .arg(tr("AI tool: Subtitles from Audio"), tr("optional"),
                        tr("Writes down what is said in the timeline's audio with a speech "
                           "model that runs on this computer. Each model is downloaded only when "
                           "you ask."));
        for (const matting::ModelInfo& m : transcribe::whisperModels())
            text += QStringLiteral("<p>%1 %2<br>%3 %4, %5 %6<br>%7 %8<br>%9 %10</p>")
                        .arg(tr("Model:"), m.name.toHtmlEscaped(), tr("Size:"),
                            matting::sizeText(m.sizeBytes), tr("Licence:"),
                            m.licence.toHtmlEscaped(), tr("Source:"), link(m.sourceUrl),
                            tr("Model file:"),
                            matting::isInstalled(m)
                                ? tr("installed (%1)")
                                      .arg(matting::sizeText(matting::installedBytes(m)))
                                : tr("not installed"));
        {
            const matting::ModelInfo& vad = transcribe::whisperVadModel();
            text += QStringLiteral("<p>%1 %2<br>%3 %4, %5 %6<br>%7 %8<br>%9 %10</p>")
                        .arg(tr("Model:"), vad.name.toHtmlEscaped(), tr("Size:"),
                            matting::sizeText(vad.sizeBytes), tr("Licence:"),
                            vad.licence.toHtmlEscaped(), tr("Source:"), link(vad.sourceUrl),
                            tr("Model file:"),
                            matting::isInstalled(vad)
                                ? tr("installed (%1)")
                                      .arg(matting::sizeText(matting::installedBytes(vad)))
                                : tr("not installed"));
        }
        text += QStringLiteral("<p>%1 %2</p>")
                    .arg(tr("Runtime:"),
                        status.runtimeCompiled ? status.runtime : tr("not part of this build"));
        if (!status.runtimeCompiled)
            text += QStringLiteral("<p>%1 %2</p>")
                        .arg(tr("Unavailable:"), status.reason.toHtmlEscaped());
        m_status->setText(text);
        m_download->setEnabled(
            !matting::isInstalled(matting::defaultModel()) && status.runtimeCompiled);
        m_remove->setEnabled(matting::installedBytes(matting::defaultModel()) > 0);
        m_downloadImage->setEnabled(
            !matting::isInstalled(matting::imageModel()) && status.runtimeCompiled);
        m_removeImage->setEnabled(matting::installedBytes(matting::imageModel()) > 0);
        m_downloadReframe->setEnabled(
            !matting::isInstalled(reframe::detectorModel()) && reframe::detectorAvailable());
        m_removeReframe->setEnabled(matting::installedBytes(reframe::detectorModel()) > 0);
        m_downloadSam2->setEnabled(!magicmask::sam2Installed() && status.runtimeCompiled);
        m_removeSam2->setEnabled(std::any_of(magicmask::sam2Models().begin(),
            magicmask::sam2Models().end(),
            [](const matting::ModelInfo& m) { return matting::installedBytes(m) > 0; }));
        m_downloadDepth->setEnabled(
            !matting::isInstalled(matting::depthModel()) && status.runtimeCompiled);
        m_removeDepth->setEnabled(matting::installedBytes(matting::depthModel()) > 0);
        m_downloadStems->setEnabled(
            !matting::isInstalled(stems::model()) && status.runtimeCompiled);
        m_removeStems->setEnabled(matting::installedBytes(stems::model()) > 0);
        m_downloadFill->setEnabled(
            !matting::isInstalled(removal::fillModel()) && status.runtimeCompiled);
        m_removeFill->setEnabled(matting::installedBytes(removal::fillModel()) > 0);
        m_downloadMagic->setEnabled(!magicmask::mobileSamInstalled() && status.runtimeCompiled);
        m_removeMagic->setEnabled(matting::installedBytes(magicmask::encoderModel()) > 0
            || matting::installedBytes(magicmask::decoderModel()) > 0);
        const auto& warpModel = aiframes::frameModel(aiframes::FrameModel::SpeedWarp);
        const auto& scaleModel = aiframes::frameModel(aiframes::FrameModel::SuperScale);
        m_downloadWarp->setEnabled(!matting::isInstalled(warpModel) && status.runtimeCompiled);
        m_removeWarp->setEnabled(matting::installedBytes(warpModel) > 0);
        m_downloadScale->setEnabled(!matting::isInstalled(scaleModel) && status.runtimeCompiled);
        m_removeScale->setEnabled(matting::installedBytes(scaleModel) > 0);
        m_clearFrames->setEnabled(aiframes::FrameService::instance().cacheBytes() > 0);
        const qint64 bytes = matting::MatteService::instance().cache().sizeBytes();
        m_cache->setText(tr("Matte cache: %1 (kept so a clip is cut out only once)")
                .arg(matting::sizeText(bytes)));
        m_clear->setEnabled(bytes > 0);
    }

    QPushButton* m_downloadReframe = nullptr;
    QPushButton* m_removeReframe = nullptr;
    QLabel* m_status = nullptr;
    QLabel* m_cache = nullptr;
    QPushButton* m_download = nullptr;
    QPushButton* m_remove = nullptr;
    QPushButton* m_downloadImage = nullptr;
    QPushButton* m_removeImage = nullptr;
    QPushButton* m_downloadSam2 = nullptr;
    QPushButton* m_removeSam2 = nullptr;
    QPushButton* m_downloadFill = nullptr;
    QPushButton* m_removeFill = nullptr;
    QPushButton* m_downloadStems = nullptr;
    QPushButton* m_removeStems = nullptr;
    QPushButton* m_downloadDepth = nullptr;
    QPushButton* m_removeDepth = nullptr;
    QPushButton* m_downloadMagic = nullptr;
    QPushButton* m_removeMagic = nullptr;
    QPushButton* m_clear = nullptr;
    QPushButton* m_downloadWarp = nullptr;
    QPushButton* m_removeWarp = nullptr;
    QPushButton* m_downloadScale = nullptr;
    QPushButton* m_removeScale = nullptr;
    QPushButton* m_clearFrames = nullptr;
};

} // namespace

void registerAiModelsPage(SettingsPageRegistry& pages)
{
    SettingsPageInfo page {QStringLiteral("ai_models"), tr("AI Models"),
        QStringLiteral("applications-science"), 60,
        [](QWidget* parent) { return new AiModelsPage(parent); }, QStringLiteral("system"),
        QString()};
    pages.add(std::move(page));
}

} // namespace kk
