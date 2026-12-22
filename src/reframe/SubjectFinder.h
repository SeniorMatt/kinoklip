// SPDX-License-Identifier: GPL-3.0-or-later
// SubjectFinder — the simple, model-free search for the subject of Smart Reframe's Auto mode:
// colour that stands out, skin-like colour, movement and a preference for the middle. Also the
// scene cut test. It knows nothing about what a thing is; see SubjectDetector.h for the
// optional AI detector.
#pragma once

#include "reframe/SmartReframe.h"

#include <QImage>

#include <vector>

namespace kk::reframe {

/// Looks at the frames of one clip in order (forwards or backwards).
class SubjectFinder
{
public:
    /// The most likely subject of @p picture; @p cut (optional) tells whether the picture is a
    /// different shot from the one before.
    [[nodiscard]] Subject find(const QImage& picture, bool* cut = nullptr);
    /// Forgets the frames seen so far.
    void reset();

private:
    std::vector<float> m_previous; ///< grey of the last picture
    std::vector<float> m_histogram;
    Subject m_last;
    bool m_hasLast = false;
};

} // namespace kk::reframe
