// SPDX-License-Identifier: GPL-3.0-or-later
// ColorFrameSource — the pictures the Color page computes beside the viewer: the ungraded
// frame at the playhead (qualifier picker, highlight, node thumbnails) and the graded
// thumbnails of the clips strip. Renders through PlaybackEngine::renderImage(), one request in
// flight; the grading of those pictures runs on the CPU (render::applyGrade()).
#pragma once

#include "core/Grade.h"
#include "playback/PlaybackEngine.h"
#include "ui/common/StyleTokens.h"

#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QVector>

#include <cstdint>
#include <functional>
#include <memory>

class QTimer;
template<typename T>
class QFutureWatcher;

namespace kk {

class ColorSession;
class Project;
struct RenderedFrame;

/// Pictures for the Color page.
///
/// **Input picture.** input() is the program frame at the playhead rendered WITHOUT grades
/// (for the timeline grade: with the clip grades, without the timeline grade; inputGrades()),
/// kInputWidth wide: what the grade starts from when the clip covers the frame (the
/// clip-content mapping of transformed clips is approximated by the full frame; see
/// docs/color-page.md, "Full page"). It is refreshed a moment after the playhead stops or the
/// timeline changes, never while playing.
///
/// **Thumbnails.** thumbnail() is a clip's graded picture at its middle frame, thumbSize(), graded
/// also while the viewers bypass the grades (Shift+D); refreshed when the clip, its grade or the
/// timeline grade change. It is the clip itself: the other video tracks are left out
/// (isolatedTimeline()), so a clip that a higher track covers shows its own picture (spec 178).
///
/// **Detail pictures.** For the split screen and the Lightbox: setDetailClips() names the clips
/// whose graded picture is wanted at a given width (the clip's middle frame; the clip under the
/// playhead at the playhead), detail() returns them once rendered. Nothing is rendered for an
/// empty list; a new list drops the pictures of clips that left it.
///
/// Thread-safety: GUI thread only (the renders complete on the compositor's threads).
class ColorFrameSource : public QObject
{
    Q_OBJECT
public:
    static constexpr int kInputWidth = 960;
    /// Clip thumbnail size: 128 x 72 in the Resolve look, 112 x 63 otherwise.
    static QSize thumbSize() { return style::resolveLook() ? QSize(128, 72) : QSize(112, 63); }

    /// How highlight() shows the key.
    enum class HighlightMode {
        Grey, ///< the graded picture where the key is, flat grey elsewhere
        BlackWhite ///< the key as a white-on-black matte
    };

    /// A copy of @p data in which only the video track of clip @p clipId shows (the other video
    /// tracks are disabled): rendering it gives the clip's own picture, with its transform,
    /// effects, grade and transitions, whatever other tracks cover it or lie under it. Null for a
    /// clip that has no picture of its own (an adjustment clip works on what lies below it), an
    /// audio or subtitle clip, or an unknown id.
    [[nodiscard]] static std::shared_ptr<const TimelineData> isolatedTimeline(
        const TimelineData& data, quint64 clipId);

    ColorFrameSource(
        PlaybackEngine* engine, Project* project, ColorSession* session, QObject* parent = nullptr);
    ~ColorFrameSource() override;

    /// Renders only while active (the page is shown).
    void setActive(bool active);
    [[nodiscard]] bool isActive() const { return m_active; }

    /// Renders @p timeline at @p frame and waits for it with the event loop running (Shot
    /// Match and its progress dialog). Null without a compositor.
    [[nodiscard]] QImage renderNow(
        std::shared_ptr<const TimelineData> timeline, int64_t frame, QSize size);

    /// The ungraded playhead frame (null before the first render).
    [[nodiscard]] const QImage& input() const { return m_input; }
    /// Sets the input picture directly (tests, and engines without a compositor).
    void setInput(const QImage& image);
    /// Re-renders the input picture soon (debounced).
    void refreshInput();
    /// The grades the input picture is rendered with: none for a clip grade, the clip grades
    /// for the timeline grade (which comes after them).
    [[nodiscard]] PlaybackEngine::ImageGrades inputGrades() const;

    /// The picture node @p nodeId receives, from input() (@p size: scaled first; empty = the
    /// input's size). Unknown node: input().
    [[nodiscard]] QImage nodeInput(quint64 nodeId, QSize size = {}) const;
    /// The output of node @p nodeId (the grade cut at that node), scaled to @p size.
    [[nodiscard]] QImage nodeOutput(quint64 nodeId, QSize size) const;
    /// The highlight picture of node @p nodeId: its key (qualifier x windows x mix) over the
    /// input, in @p mode. Null without an input picture or node.
    [[nodiscard]] QImage highlight(quint64 nodeId, HighlightMode mode) const;
    /// The straight colour of node @p nodeId's input at picture fraction @p uv (0..1), the
    /// qualifier picker's sample (a 3 x 3 average). False without an input picture.
    bool sampleNodeInput(quint64 nodeId, QPointF uv, float rgb[3]) const;

    /// The graded thumbnail of @p clipId (null until rendered).
    [[nodiscard]] QImage thumbnail(quint64 clipId) const { return m_thumbs.value(clipId).image; }
    /// Re-renders the thumbnails whose clip or grade changed (debounced).
    void refreshThumbnails();

    /// The clips whose detail picture is wanted, @p width pixels wide (the timeline's aspect).
    void setDetailClips(const QVector<quint64>& clipIds, int width);
    [[nodiscard]] QVector<quint64> detailClips() const { return m_detailIds; }
    /// The graded detail picture of @p clipId (null until rendered or not wanted).
    [[nodiscard]] QImage detail(quint64 clipId) const { return m_details.value(clipId).image; }
    /// Sets a detail picture directly (tests, and engines without a compositor).
    void setDetailImage(quint64 clipId, const QImage& image);

Q_SIGNALS:
    void inputChanged();
    void thumbnailChanged(quint64 clipId);
    void detailChanged(quint64 clipId);

private:
    struct Thumb
    {
        QImage image;
        QByteArray signature;
    };
    struct Job
    {
        int64_t frame = 0;
        QSize size;
        PlaybackEngine::ImageGrades grades = PlaybackEngine::ImageGrades::All;
        bool input = false; ///< the input picture (a newer one replaces it in the queue)
        /// Render this timeline (PlaybackEngine::renderImageOf) instead of the program.
        std::shared_ptr<const TimelineData> timeline;
        std::function<void(const QImage&)> done;
    };

    /// A copy of the current grade whose output is @p nodeId's input (or the node itself).
    [[nodiscard]] ClipGrade cutAt(quint64 nodeId, bool includeNode) const;
    [[nodiscard]] QByteArray signature(quint64 clipId) const;
    void renderInputNow();
    /// The grades before the graph being edited (Group Pre-Clip, the clip's) onto @p image.
    void applyEarlierStages(QImage& image) const;
    void renderThumbnailsNow();
    void renderDetailsNow();
    void enqueue(Job job);
    void runNext();
    void onRendered();

    QPointer<PlaybackEngine> m_engine;
    Project* m_project = nullptr;
    QPointer<ColorSession> m_session;
    bool m_active = false;
    QImage m_input;
    QHash<quint64, Thumb> m_thumbs;
    QHash<quint64, Thumb> m_details;
    QVector<quint64> m_detailIds;
    int m_detailWidth = 480;
    QTimer* m_inputTimer = nullptr;
    QTimer* m_thumbTimer = nullptr;
    QVector<Job> m_queue;
    Job m_running;
    bool m_busy = false;
    QFutureWatcher<std::shared_ptr<const RenderedFrame>>* m_watcher = nullptr;
};

} // namespace kk
