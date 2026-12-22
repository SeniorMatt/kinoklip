// SPDX-License-Identifier: GPL-3.0-or-later
// FeatureTracker — finds corners spread over the picture and follows all of them from frame to
// frame: Shi-Tomasi corner score, one corner per grid cell, pyramidal Lucas-Kanade with a
// forward-backward check. Textbook methods, written for Kinoklip. Pure functions on grey
// pictures.
#pragma once

#include "compositing/tracking/PointTracker.h"
#include "compositing/tracking/camera/CameraSolver.h"

#include <array>
#include <vector>


namespace kk::camtrack {

/// First every frame in order with addFrame(), then, to follow late features back to where they
/// first showed, the frames again from the last but one to the first with addEarlierFrame().
class FeatureTracker
{
public:
    explicit FeatureTracker(int maxFeatures = 300);

    /// The next frame. @p exclude (may be null; any size) is white where nothing is to be tracked.
    void addFrame(const tracking::GrayImage& frame, const tracking::GrayImage* exclude = nullptr);
    /// Frame @p index, one before the frame of the previous call.
    void addEarlierFrame(int index, const tracking::GrayImage& frame,
        const tracking::GrayImage* exclude = nullptr);
    [[nodiscard]] int frames() const { return m_set.frames; }
    /// Features followed into the latest frame.
    [[nodiscard]] int activeCount() const { return int(m_active.size()); }
    /// The tracks of at least @p minLength frames.
    [[nodiscard]] TrackSet tracks(int minLength) const;

private:
    using Pyramid = std::vector<tracking::GrayImage>;
    struct Active
    {
        size_t track = 0;
        float x = 0, y = 0; ///< pixel coordinates (pixel centres at integers)
        std::array<float, 4> shape {1, 0, 0, 1}; ///< how the first look of it is deformed now
    };
    [[nodiscard]] static Pyramid pyramid(const tracking::GrayImage& frame);
    void detect(const tracking::GrayImage* exclude);
    /// Follows @p a into @p next; false when it is lost or no longer looks like itself.
    bool advance(Active& a, const Pyramid& next, const tracking::GrayImage* exclude) const;

    int m_maxFeatures;
    TrackSet m_set;
    std::vector<Active> m_active;
    /// Per track: the window around the feature where it was found, zero mean and unit length.
    std::vector<std::vector<float>> m_looks;
    Pyramid m_previous;
    int m_previousIndex = 0;
    bool m_backward = false;
};

} // namespace kk::camtrack
