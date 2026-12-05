// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/SpeechModels.h"

#include <QCoreApplication>

namespace kk::transcribe {

namespace {

matting::ModelInfo make(const char* id, const char* name, const char* file, qint64 size,
    const char* sha, const QString& description, const QString& memory)
{
    matting::ModelInfo m;
    m.id = QString::fromLatin1(id);
    m.name = QString::fromLatin1(name);
    m.description = description;
    m.fileName = QString::fromLatin1(file);
    m.sizeBytes = size;
    m.sha256 = QString::fromLatin1(sha);
    m.url = QUrl(QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp/resolve/main/")
        + QString::fromLatin1(file));
    m.licence = QStringLiteral("MIT (OpenAI Whisper weights and whisper.cpp)");
    m.licenceUrl = QUrl(QStringLiteral("https://github.com/openai/whisper/blob/main/LICENSE"));
    m.sourceUrl = QUrl(QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp"));
    m.memoryNote = memory;
    return m;
}

const QVector<matting::ModelInfo>& all()
{
    static const QVector<matting::ModelInfo> models = {
        make("whisper-tiny", "Whisper Tiny", "ggml-tiny.bin", 77691713,
            "be07e048e1e599ad46341c8d2a135645097a538221678b7acdd1b1919c6e1b21",
            QCoreApplication::translate("kk::transcribe",
                "Optional AI: turns speech into text on your computer; nothing is sent "
                "anywhere. Fastest, least exact: for a quick draft or clear speech."),
            QCoreApplication::translate("kk::transcribe", "Needs about 0.5 GB of free memory.")),
        make("whisper-base", "Whisper Base", "ggml-base.bin", 147951465,
            "60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe",
            QCoreApplication::translate("kk::transcribe",
                "Optional AI: turns speech into text on your computer; nothing is sent "
                "anywhere. A good balance of speed and accuracy."),
            QCoreApplication::translate("kk::transcribe", "Needs about 0.7 GB of free memory.")),
        make("whisper-small", "Whisper Small", "ggml-small.bin", 487601967,
            "1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b",
            QCoreApplication::translate("kk::transcribe",
                "Optional AI: turns speech into text on your computer; nothing is sent "
                "anywhere. More exact, also with accents and other languages, but slower."),
            QCoreApplication::translate("kk::transcribe", "Needs about 1.5 GB of free memory."))};
    return models;
}

} // namespace

const QVector<const matting::ModelInfo*>& speechModels()
{
    static const QVector<const matting::ModelInfo*> list = [] {
        QVector<const matting::ModelInfo*> l;
        for (const matting::ModelInfo& m : all())
            l.push_back(&m);
        return l;
    }();
    return list;
}

QString defaultSpeechModelId()
{
    return QStringLiteral("whisper-base");
}

const matting::ModelInfo& speechModel(const QString& id)
{
    for (const matting::ModelInfo* m : speechModels())
        if (m->id == id)
            return *m;
    return speechModel(defaultSpeechModelId());
}

} // namespace kk::transcribe
