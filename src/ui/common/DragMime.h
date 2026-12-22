// SPDX-License-Identifier: GPL-3.0-or-later
// DragMime — MIME types shared by every drag source / drop target in the UI.
// Keeping them in one header is the contract between panels (media pool, effects library,
// source viewer) and the timeline, which are written independently.
#pragma once

namespace kk::mime {

/// Media pool items. Payload: UTF-8, newline-separated MediaItem ids.
inline constexpr char MediaItems[] = "application/x-kinoklip-media-ids";

/// A ranged source clip dragged from the source viewer.
/// Payload: UTF-8 JSON {"mediaId": str, "inUs": int64, "outUs": int64} (out exclusive), plus
/// optionally "parts": "video" or "audio" (the Clip Monitor's drag grips: only that part of the
/// range is dropped; absent = video and audio).
inline constexpr char SourceRange[] = "application/x-kinoklip-source-range";

/// An effect, transition or generator from the effects library.
/// Payload: UTF-8 EffectRegistry descriptor id (e.g. "gaussian_blur", "cross_dissolve",
/// "text_title").
inline constexpr char Effect[] = "application/x-kinoklip-effect";

/// Clips of one timeline dragged onto another (stacked timelines; always a copy).
/// Payload: UTF-8 JSON {"timeline": uid, "clips": [clip ids], "grabFrames": int64} where
/// grabFrames is the distance from the earliest dragged clip's start to the grab point.
inline constexpr char TimelineClips[] = "application/x-kinoklip-timeline-clips";

/// A node type from the Compositing page's Nodes library (dropped on the node editor).
/// Payload: UTF-8 node type id ("merge", "fx:gaussian_blur", ...).
inline constexpr char CompNodeType[] = "application/x-kinoklip-comp-node-type";

/// A node of the open composition dragged from the node editor onto a viewer.
/// Payload: UTF-8 decimal CompNode::id.
inline constexpr char CompNode[] = "application/x-kinoklip-comp-node";

/// A result of the Online Resources panel that is not downloaded yet.
/// Payload: UTF-8 JSON of online::Result (checked again by online::Result::fromJson()).
inline constexpr char OnlineResult[] = "application/x-kinoklip-online-result";

} // namespace kk::mime
