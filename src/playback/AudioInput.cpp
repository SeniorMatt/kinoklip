// SPDX-License-Identifier: GPL-3.0-or-later
#include "playback/AudioInput.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QAudioSource>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QIODevice>
#include <QMediaDevices>
#include <QtGlobal>

#include <algorithm>
#include <cstring>

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QPermissions>
#endif

namespace kk {

QList<AudioInputDevice> systemAudioInputs()
{
    QList<AudioInputDevice> out;
    const QAudioDevice def = QMediaDevices::defaultAudioInput();
    if (!def.isNull())
        out.append({def.id(), def.description(), true});
    for (const QAudioDevice& d : QMediaDevices::audioInputs()) {
        if (d.id() != def.id())
            out.append({d.id(), d.description(), false});
    }
    return out;
}

QString systemAudioInputProblem()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (QCoreApplication::instance()
        && QCoreApplication::instance()->checkPermission(QMicrophonePermission {})
            == Qt::PermissionStatus::Denied) {
        return QCoreApplication::translate("kk::AudioInput",
            "The operating system does not let Kinoklip use the microphone. Allow it in the "
            "system's privacy settings.");
    }
#endif
    if (systemAudioInputs().isEmpty()) {
        return QCoreApplication::translate("kk::AudioInput",
            "No microphone or other audio input was found. Connect one and try again.");
    }
    return {};
}

namespace {

/// Microphone through QAudioSource, converted to interleaved float.
class QtAudioInput final : public AudioInput
{
public:
    explicit QtAudioInput(const QAudioDevice& device)
        : m_device(device)
    {
        m_format = device.preferredFormat();
        if (device.minimumSampleRate() <= 48000 && device.maximumSampleRate() >= 48000)
            m_format.setSampleRate(48000);
        if (m_format.channelCount() < 1)
            m_format.setChannelCount(1);
        if (!device.isFormatSupported(m_format))
            m_format = device.preferredFormat();
    }

    ~QtAudioInput() override { stop(); }

    bool start() override
    {
        if (m_source)
            return true;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        // macOS asks the user the first time; the device is opened on the next try.
        if (qApp->checkPermission(QMicrophonePermission {}) == Qt::PermissionStatus::Undetermined) {
            qApp->requestPermission(QMicrophonePermission {}, qApp, [](const QPermission&) {});
            if (qApp->checkPermission(QMicrophonePermission {})
                != Qt::PermissionStatus::Granted) {
                m_error = QCoreApplication::translate("kk::AudioInput",
                    "Allow Kinoklip to use the microphone, then try again.");
                return false;
            }
        }
#endif
        m_source = new QAudioSource(m_device, m_format, this);
        m_io = m_source->start();
        if (!m_io || m_source->error() != QAudio::NoError) {
            m_error = QCoreApplication::translate(
                "kk::AudioInput", "The microphone could not be opened (%1).")
                          .arg(m_device.description());
            stop();
            return false;
        }
        connect(m_io, &QIODevice::readyRead, this, &QtAudioInput::drain);
        // Unplugged: not every sound server reports it through the stream.
        connect(&m_devices, &QMediaDevices::audioInputsChanged, this, [this] {
            if (!m_source)
                return;
            for (const QAudioDevice& d : QMediaDevices::audioInputs()) {
                if (d.id() == m_device.id())
                    return;
            }
            m_error = QCoreApplication::translate(
                "kk::AudioInput", "The microphone was disconnected (%1).")
                          .arg(m_device.description());
            stop();
            emit failed(m_error);
        });
        connect(m_source, &QAudioSource::stateChanged, this, [this](QAudio::State state) {
            if (state == QAudio::StoppedState && m_source && m_source->error() != QAudio::NoError) {
                m_error = QCoreApplication::translate(
                    "kk::AudioInput", "The microphone stopped delivering sound (%1).")
                              .arg(m_device.description());
                stop();
                emit failed(m_error);
            }
        });
        return true;
    }

    void stop() override
    {
        if (!m_source)
            return;
        QAudioSource* source = m_source;
        m_source = nullptr;
        m_io = nullptr;
        source->disconnect(this);
        m_devices.disconnect(this);
        source->stop();
        source->deleteLater();
    }

    [[nodiscard]] int sampleRate() const override { return m_format.sampleRate(); }
    [[nodiscard]] int channels() const override { return m_format.channelCount(); }

    [[nodiscard]] qint64 latencyUs() const override
    {
        // Qt does not report the capture latency; the size of the capture buffer is the delay
        // between a sound and the moment its block can be read.
        const qint64 bps
            = qint64(m_format.bytesPerSample()) * m_format.channelCount() * m_format.sampleRate();
        const qint64 buffer = m_source ? m_source->bufferSize() : 0;
        return bps > 0 ? buffer * 1000000 / bps : 0;
    }

private:
    void drain()
    {
        if (!m_io)
            return;
        const QByteArray bytes = m_io->readAll();
        const int width = m_format.bytesPerSample();
        const qsizetype count = width > 0 ? bytes.size() / width : 0;
        if (count == 0)
            return;
        std::vector<float> block(static_cast<size_t>(count));
        const char* p = bytes.constData();
        switch (m_format.sampleFormat()) {
        case QAudioFormat::Float:
            std::memcpy(block.data(), p, size_t(count) * sizeof(float));
            break;
        case QAudioFormat::Int16:
            for (qsizetype i = 0; i < count; ++i) {
                qint16 v;
                std::memcpy(&v, p + i * 2, 2);
                block[size_t(i)] = float(v) / 32768.0f;
            }
            break;
        case QAudioFormat::Int32:
            for (qsizetype i = 0; i < count; ++i) {
                qint32 v;
                std::memcpy(&v, p + i * 4, 4);
                block[size_t(i)] = float(double(v) / 2147483648.0);
            }
            break;
        case QAudioFormat::UInt8:
            for (qsizetype i = 0; i < count; ++i)
                block[size_t(i)] = (float(quint8(p[i])) - 128.0f) / 128.0f;
            break;
        default:
            return;
        }
        emit samples(block);
    }

    QMediaDevices m_devices;
    QAudioDevice m_device;
    QAudioFormat m_format;
    QAudioSource* m_source = nullptr;
    QIODevice* m_io = nullptr;
};

class QtAudioMonitor final : public AudioMonitor
{
public:
    QtAudioMonitor(const QAudioDevice& device, const QAudioFormat& format)
        : m_sink(device, format)
    {
        // Room for a count-in beep; what is monitored never queues up (see write()).
        m_sink.setBufferSize(format.sampleRate() / 5 * format.bytesPerFrame());
        m_bytesPerSecond = qsizetype(format.sampleRate()) * format.bytesPerFrame();
        m_io = m_sink.start();
        m_clock.start();
    }
    void write(const std::vector<float>& block) override
    {
        // More than 60 ms still waiting: drop the block, so the monitoring does not lag.
        // (Counted by the clock: bytesFree() does not tell that on every sound server.)
        if (!m_io)
            return;
        const qint64 now = m_clock.elapsed() * 1000;
        if (m_queuedUntilUs - now > 60'000)
            return;
        const qsizetype bytes = qsizetype(block.size() * sizeof(float));
        m_io->write(reinterpret_cast<const char*>(block.data()),
            std::min(bytes, m_sink.bytesFree() / qsizetype(sizeof(float)) * qsizetype(sizeof(float))));
        m_queuedUntilUs = std::max(m_queuedUntilUs, now) + bytes * 1'000'000 / m_bytesPerSecond;
    }
    [[nodiscard]] bool isOpen() const { return m_io != nullptr; }

private:
    QAudioSink m_sink;
    qsizetype m_bytesPerSecond = 0;
    QElapsedTimer m_clock;
    qint64 m_queuedUntilUs = 0; ///< on m_clock: when what was written has played
    QIODevice* m_io = nullptr;
};

} // namespace

AudioMonitorFactory qtAudioMonitorFactory()
{
    return [](int sampleRate, int channels) -> std::unique_ptr<AudioMonitor> {
        const QAudioDevice device = QMediaDevices::defaultAudioOutput();
        QAudioFormat format;
        format.setSampleRate(sampleRate);
        format.setChannelCount(channels);
        format.setSampleFormat(QAudioFormat::Float);
        if (device.isNull() || qEnvironmentVariableIsSet("KK_NO_AUDIO")
            || !device.isFormatSupported(format))
            return nullptr;
        auto monitor = std::make_unique<QtAudioMonitor>(device, format);
        if (!monitor->isOpen())
            return nullptr;
        return monitor;
    };
}

AudioInputFactory qtAudioInputFactory()
{
    return [](const QByteArray& deviceId, QString* error) -> std::unique_ptr<AudioInput> {
        QAudioDevice chosen;
        if (!deviceId.isEmpty()) {
            for (const QAudioDevice& d : QMediaDevices::audioInputs()) {
                if (d.id() == deviceId)
                    chosen = d;
            }
        }
        if (chosen.isNull())
            chosen = QMediaDevices::defaultAudioInput();
        if (chosen.isNull()) {
            if (error)
                *error = systemAudioInputProblem();
            return nullptr;
        }
        return std::make_unique<QtAudioInput>(chosen);
    };
}

} // namespace kk
