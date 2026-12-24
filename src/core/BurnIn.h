// SPDX-License-Identifier: GPL-3.0-or-later
// Data burn-in: text and a logo drawn over the finished picture (timecode, clip name, date ...).
// Held by every timeline for the project (kept equal by the Project) and, optionally, by a clip.
#pragma once

#include <QJsonObject>
#include <QString>

#include <array>

namespace kk {

/// What can be burnt in, in the order they stack when two share a corner.
enum class BurnInItem {
    Timecode, ///< record timecode of the frame
    SourceTimecode, ///< timecode of the source media of the top clip
    FrameNumber, ///< timeline frame, from 0
    ClipName,
    FileName,
    Date, ///< the day of the rendering
    CustomText,
    Logo ///< a picture file
};
inline constexpr int kBurnInItems = 8;

/// The nine places: row by row from the top left (0) to the bottom right (8).
inline constexpr int kBurnInPlaces = 9;

struct BurnInField
{
    bool on = false;
    int place = 7; ///< bottom centre
    friend bool operator==(const BurnInField&, const BurnInField&) = default;
};

struct BurnInSettings
{
    std::array<BurnInField, kBurnInItems> items {{{false, 7}, {false, 1}, {false, 8}, {false, 0},
        {false, 2}, {false, 6}, {false, 4}, {false, 2}}};
    QString text; ///< BurnInItem::CustomText
    QString logoPath; ///< BurnInItem::Logo
    double size = 3.5; ///< text height, % of the picture height (1 - 20)
    double logoSize = 12.0; ///< logo width, % of the picture width (1 - 100)
    double opacity = 1.0; ///< 0 - 1, text, background and logo
    double background = 0.5; ///< opacity of the black box behind the text, 0 - 1
    bool inStills = false; ///< also in grabbed stills (project settings only)

    [[nodiscard]] const BurnInField& field(BurnInItem i) const { return items[size_t(i)]; }
    [[nodiscard]] BurnInField& field(BurnInItem i) { return items[size_t(i)]; }
    /// True when something would be drawn.
    [[nodiscard]] bool isActive() const
    {
        for (const BurnInField& f : items) {
            if (f.on)
                return true;
        }
        return false;
    }
    friend bool operator==(const BurnInSettings&, const BurnInSettings&) = default;
};

/// Only what differs from the defaults ({} for default settings).
[[nodiscard]] QJsonObject burnInToJson(const BurnInSettings& s);
/// Reads burnInToJson(); values are clamped, missing keys are the defaults.
[[nodiscard]] BurnInSettings burnInFromJson(const QJsonObject& o);

} // namespace kk
