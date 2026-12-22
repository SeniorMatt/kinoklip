// SPDX-License-Identifier: GPL-3.0-or-later
#include "transcribe/WhisperModels.h"

#include <QCoreApplication>
#include <QLocale>

#include <algorithm>

namespace kk::transcribe {

namespace {

// Pinned revision of the ggerganov/whisper.cpp model repository, so the sizes and hashes below
// stay true even if the repository changes later.
constexpr const char* kRevision = "5359861c739e955e79d9a303bcbc70fb988958b1";

matting::ModelInfo make(const char* id, const char* name, const char* file, qint64 size,
    const char* sha, const QString& description)
{
    matting::ModelInfo m;
    m.id = QString::fromLatin1(id);
    m.name = QString::fromLatin1(name);
    m.description = description;
    m.fileName = QString::fromLatin1(file);
    m.sizeBytes = size;
    m.sha256 = QString::fromLatin1(sha);
    m.url = QUrl(QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp/resolve/%1/%2")
                     .arg(QString::fromLatin1(kRevision), m.fileName));
    // OpenAI Whisper weights are MIT; ggerganov's ggml conversion keeps that licence.
    m.licence = QStringLiteral("MIT (OpenAI Whisper)");
    m.licenceUrl = QUrl(QStringLiteral("https://github.com/openai/whisper/blob/main/LICENSE"));
    m.sourceUrl = QUrl(QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp"));
    return m;
}

// ggml-org/whisper-vad (Silero VAD v6.2.0 converted for whisper.cpp), pinned like the speech models.
constexpr const char* kVadRevision = "9ffd54a1e1ee413ddf265af9913beaf518d1639b";

QString tr(const char* text)
{
    return QCoreApplication::translate("kk::transcribe", text);
}

QVector<matting::ModelInfo> build()
{
    QVector<matting::ModelInfo> v;
    v.append(make("whisper-tiny-q5_1", "Speech model: Tiny", "ggml-tiny-q5_1.bin", 32152673,
        "818710568da3ca15689e31a743197b520007872ff9576237bda97bd1b469c3d7",
        tr("Optional AI for subtitles: the fastest speech model, least accurate. It runs on your "
           "computer; nothing is sent anywhere.")));
    v.append(make("whisper-base-q5_1", "Speech model: Base", "ggml-base-q5_1.bin", 59707625,
        "422f1ae452ade6f30a004d7e5c6a43195e4433bc370bf23fac9cc591f01a8898",
        tr("Optional AI for subtitles: a good balance of speed and accuracy. It runs on your "
           "computer; nothing is sent anywhere.")));
    v.append(make("whisper-small-q5_1", "Speech model: Small", "ggml-small-q5_1.bin", 190085487,
        "ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb",
        tr("Optional AI for subtitles: more accurate, slower. It runs on your computer; nothing "
           "is sent anywhere.")));
    v.append(make("whisper-medium-q5_0", "Speech model: Medium", "ggml-medium-q5_0.bin", 539212467,
        "19fea4b380c3a618ec4723c3eef2eb785ffba0d0538cf43f8f235e7b3b34220f",
        tr("Optional AI for subtitles: the most accurate here, and slow on a computer without a "
           "fast processor. It runs on your computer; nothing is sent anywhere.")));
    return v;
}

} // namespace

const QVector<matting::ModelInfo>& whisperModels()
{
    static const QVector<matting::ModelInfo> models = build();
    return models;
}

const matting::ModelInfo& whisperVadModel()
{
    static const matting::ModelInfo m = [] {
        matting::ModelInfo v;
        v.id = QStringLiteral("whisper-vad-silero-v6.2.0");
        v.name = QStringLiteral("Speech detector: Silero VAD");
        v.description = tr("Finds where somebody is speaking, so the subtitles are not invented over "
                           "silence or music. It is small and runs on your computer; nothing is sent "
                           "anywhere.");
        v.fileName = QStringLiteral("ggml-silero-v6.2.0.bin");
        v.sizeBytes = 885098;
        v.sha256 = QStringLiteral("2aa269b785eeb53a82983a20501ddf7c1d9c48e33ab63a41391ac6c9f7fb6987");
        v.url = QUrl(QStringLiteral("https://huggingface.co/ggml-org/whisper-vad/resolve/%1/%2")
                         .arg(QString::fromLatin1(kVadRevision), v.fileName));
        v.licence = QStringLiteral("MIT (Silero VAD)");
        v.licenceUrl = QUrl(QStringLiteral("https://github.com/snakers4/silero-vad/blob/master/LICENSE"));
        v.sourceUrl = QUrl(QStringLiteral("https://huggingface.co/ggml-org/whisper-vad"));
        return v;
    }();
    return m;
}

const matting::ModelInfo& defaultWhisperModel()
{
    return whisperModels().at(1);
}

const matting::ModelInfo* whisperModelById(const QString& id)
{
    for (const auto& m : whisperModels())
        if (m.id == id)
            return &m;
    return nullptr;
}

QVector<LanguageChoice> whisperLanguages()
{
    static const char* const codes[] = {"en", "zh", "de", "es", "ru", "ko", "fr", "ja", "pt", "tr",
        "pl", "ca", "nl", "ar", "sv", "it", "id", "hi", "fi", "vi", "he", "uk", "el", "ms", "cs",
        "ro", "da", "hu", "ta", "no", "th", "ur", "hr", "bg", "lt", "la", "mi", "ml", "cy", "sk",
        "te", "fa", "lv", "bn", "sr", "az", "sl", "kn", "et", "mk", "br", "eu", "is", "hy", "ne",
        "mn", "bs", "kk", "sq", "sw", "gl", "mr", "pa", "si", "km", "sn", "yo", "so", "af", "oc",
        "ka", "be", "tg", "sd", "gu", "am", "yi", "lo", "uz", "fo", "ht", "ps", "tk", "nn", "mt",
        "sa", "lb", "my", "bo", "tl", "mg", "as", "tt", "haw", "ln", "ha", "ba", "jw", "su", "yue"};
    QVector<LanguageChoice> list;
    for (const char* c : codes) {
        LanguageChoice l;
        l.code = QString::fromLatin1(c);
        const QString code = l.code == QLatin1String("jw") ? QStringLiteral("jv") : l.code;
        const QLocale loc(code);
        l.name = loc.language() == QLocale::C ? l.code
                                             : QLocale::languageToString(loc.language());
        list.append(l);
    }
    std::sort(list.begin(), list.end(), [](const LanguageChoice& a, const LanguageChoice& b) {
        return QString::localeAwareCompare(a.name, b.name) < 0;
    });
    list.prepend({QString(), tr("Auto-detect")});
    return list;
}

bool whisperAvailable()
{
#ifdef KK_HAVE_WHISPER
    return true;
#else
    return false;
#endif
}

QString whisperUnavailableReason()
{
    return tr("This build of Kinoklip does not include the speech engine (whisper.cpp). "
              "Build with -DKK_WITH_WHISPER=ON to get Create Subtitles from Audio.");
}

} // namespace kk::transcribe
