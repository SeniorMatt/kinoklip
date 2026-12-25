// SPDX-License-Identifier: GPL-3.0-or-later
#include "removal/FillService.h"

#include "media/VideoDecoder.h"
#include "removal/FillMath.h"
#include "removal/FillStore.h"

#include <QCoreApplication>
#include <QMap>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <thread>

namespace kk::removal {

namespace {
constexpr int kEdge = 1280; ///< long side the fill is made at
} // namespace

struct FillService::Impl
{
    std::thread thread;
    std::atomic<bool> cancel {false};
    bool running = false;
    quint64 id = 0;
    int done = 0;
    int total = 0;
    QMap<quint64, QString> messages;
    FrameSource source;
    InpainterFactory factory;
};

FillService::FillService()
    : d(std::make_unique<Impl>())
{
    if (auto* app = QCoreApplication::instance())
        connect(app, &QCoreApplication::aboutToQuit, this, [this] {
            d->cancel = true;
            if (d->thread.joinable())
                d->thread.join();
        });
}

FillService::~FillService()
{
    d->cancel = true;
    if (d->thread.joinable())
        d->thread.join();
}

FillService& FillService::instance()
{
    static FillService service;
    return service;
}

bool FillService::start(FillRequest request)
{
    if (d->running || request.ms.empty() || !request.hole || request.fillId == 0)
        return false;
    if (d->thread.joinable())
        d->thread.join();
    d->cancel = false;
    d->running = true;
    d->id = request.fillId;
    d->done = 0;
    d->total = int(request.ms.size()) * 2;
    d->messages.remove(request.fillId);
    const FrameSource source = d->source;
    const InpainterFactory factory = d->factory;
    d->thread = std::thread([this, source, factory, request = std::move(request)] {
        QThread::currentThread()->setPriority(QThread::LowPriority);
        QString why;
        std::unique_ptr<Inpainter> model;
        if (request.useModel)
            model = factory ? factory(&why)
                            : createLamaInpainter(matting::modelPath(fillModel()), &why);
        QTemporaryDir work;
        bool ok = false;
        if ((model || !request.useModel) && work.isValid()) {
            FillStore::instance().remove(request.fillId);
            media::VideoDecoder decoder;
            bool open = false;
            FillJobInput in;
            in.count = int(request.ms.size());
            in.plate = request.plate;
            in.workDirectory = work.path();
            in.inpainter = model.get();
            in.frame = [&](int i) -> QImage {
                const int64_t ms = request.ms[size_t(i)];
                if (request.frame)
                    return request.frame(i, d->cancel);
                if (source)
                    return source(request.mediaPath, ms);
                QString error;
                if (!open && !(open = decoder.open(request.mediaPath, &error)))
                    return {};
                return decoder.frameAt(ms * 1000, QSize(kEdge, kEdge));
            };
            in.hole = request.hole;
            in.output = [&](int i, const QImage& fill) {
                FillStore::instance().put(request.fillId, request.ms[size_t(i)], fill);
                return true;
            };
            in.progress = [this](int done, int) {
                QMetaObject::invokeMethod(
                    this,
                    [this, done] {
                        d->done = done;
                        emit changed();
                    },
                    Qt::QueuedConnection);
                return !d->cancel.load();
            };
            ok = fillSequence(in, &why);
        }
        const QString message = ok
            ? (request.useModel
                      ? QCoreApplication::translate("kk::removal", "The AI fill is ready.")
                      : QCoreApplication::translate("kk::removal", "The fill is ready."))
            : why.isEmpty()        ? QCoreApplication::translate("kk::removal", "Stopped.")
                                   : why;
        QMetaObject::invokeMethod(
            this, [this, message] { finish(message); }, Qt::QueuedConnection);
    });
    emit changed();
    return true;
}

void FillService::finish(const QString& message)
{
    d->running = false;
    if (d->thread.joinable())
        d->thread.join();
    d->messages.insert(d->id, message);
    emit changed();
}

void FillService::cancel()
{
    d->cancel = true;
}

bool FillService::isRunning() const
{
    return d->running;
}

quint64 FillService::runningId() const
{
    return d->running ? d->id : 0;
}

int FillService::done() const
{
    return d->done;
}

int FillService::total() const
{
    return d->total;
}

QString FillService::message(quint64 id) const
{
    return d->messages.value(id);
}

void FillService::setFrameSource(FrameSource source)
{
    d->source = std::move(source);
}

void FillService::setInpainterFactory(InpainterFactory factory)
{
    d->factory = std::move(factory);
}

bool FillService::hasStandInModel() const
{
    return bool(d->factory);
}

} // namespace kk::removal
