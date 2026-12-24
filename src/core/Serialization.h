// SPDX-License-Identifier: GPL-3.0-or-later
// JSON (de)serialization of the core value types, used by project files and the clipboard.
#pragma once

#include "core/ColorManagement.h"
#include "core/MediaItem.h"
#include "core/TimelineData.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

namespace kk::serialization {

/// Version written to the "formatVersion" field of project files. Bump it when the format
/// changes incompatibly and add a migration in Project::load().
///
/// History:
/// - 1: keyframes carry one "interp" (curve of the segment starting at the key).
/// - 2: keyframes carry Bezier handles ("in" / "out": mode string or {"mode":"free","dt","dv"})
///   and a "hold" flag. Version-1 keys are detected by their "interp" field and converted by
///   paramSetFromJson() (migrateLegacyInterp() in core/Animation.h).
/// - 3: several timelines per project ("timelines" array with "uid", "compound",
///   "useProjectSettings"; "activeTimeline", "tabs", "timelineViews"; project resolution and
///   frame rate in "project"), Nested clips ("kind": "nested", "nestedUid"), timeline /
///   compound clip items in the media pool ("kind", "timelineUid"). Files of versions 1 and 2
///   store one "timeline" object; Project::load() turns it into timeline uid 1 with a media
///   pool item, which reproduces the old project exactly.
/// - 4: clips may carry "masks" (core/Mask.h): {"id", "shape", "mode", "name"?, "enabled"?,
///   "invert"?, "closed"?, "params"?, and "points" (static shape) or "shapeKeys" (keyframes with
///   their "points")}; a point is [x, y, inX, inY, outX, outY] plus 1 when smooth. Files of
///   versions 1 - 3 have no masks and load through the older migrations unchanged; older builds
///   refuse version 4 instead of silently dropping the masks.
/// - 5: retiming. A clip's speed moved into a "retime" object {"speed", "curve" (a ParamSet
///   with the keys::RetimeFrame curve, optional), "process", "pitchCorrection"}; timelines
///   carry "retimeProcess" (the project default). Older files store a top-level clip
///   "speed": clipFromJson() reads it as a single constant-speed segment with pitch
///   correction off (audio of older projects was resampled), which plays exactly as before.
/// - 6: proxy / optimized media links ("mediaLinks": [{"mediaId", "proxy"?, "optimized"?}],
///   each {"path", "source": {"size", "mtimeMs"}, "width", "height", "format"?}), the
///   project's "cacheSettings" (core/MediaLinks.h: proxy / optimized / render cache formats,
///   background caching, proxy handling, render cache mode) and the clip flag
///   "cacheOutput" (Render Cache Clip Output). Older files get the defaults
///   (proxy handling "prefer proxies", render cache "none"); nothing else changes, so the
///   loader needs no step for 4 -> 6 or 5 -> 6; proxies already in the proxy folder are linked
///   by the application after loading (MediaLinks::autoLink()).
/// - 7: adjustment clips ("kind": "adjustment"), generator clips ("kind": "generator",
///   "generator": descriptor id, parameters in "title"), subtitle tracks ("subtitleTracks":
///   tracks with "subtitleStyle" and "language"?, holding "kind": "subtitle" clips whose text
///   and style overrides are in "title"), subtitle media pool items ("kind": "subtitle",
///   "cues": [[startUs, endUs, text], ...]). Older
///   files have none of these and load unchanged; older builds refuse version 7 instead of silently
///   dropping captions and adjustment clips.
/// - 8: multicam clips. Timelines may carry "multicam": true (always with "compound"), clips
///   "multicamAngle" (0-based angle of a Nested clip showing a multicam timeline), media
///   pool items "kind": "multicam", and media info "timecode" (embedded start timecode).
///   Every field is optional, so files of versions 1 - 7 load unchanged; older builds refuse
///   version 8 instead of showing every angle of a multicam clip stacked.
/// - 10 (attrs branch): clip fade handles ("fadeIn" / "fadeOut", frames) and Clip Attributes
///   ("attributes" on media pool file items, mirrored on their clips: "pixelAspect" [num, den],
///   "levels", "fieldOrder", "deinterlace", "rotation", "channelFormat" + "left" / "right",
///   "startTimecode"). All optional (absent = none / the file as is), so older files load
///   unchanged; older builds refuse version 10 instead of silently dropping fades and
///   attributes. (8 is multicam; 9 was the bins branch before it moved to 11.)
/// - 11: media pool organisation (bins branch; it used 9 while in development, before attrs
///   took 10). Media pool items may carry "clipColor" (palette id, core/ClipColors.h), "flags"
///   (array of flag ids), "metadata" (description, comments, keywords, scene, shot, take,
///   camera, angle, goodTake, rating; only the fields set), "added" / "modified" (ms since the
///   epoch); the media pool may carry "smartBins" ([{"id", "name", "match": "all" | "any",
///   "rules": [{"field", "op", "value"}]}], ids from core/SmartBins.h); the project stores
///   "binViews" ([{"bin", "mode", "sort", "descending"}], per-bin view mode and sort order).
///   The order of "bins" is the order of sibling bins. Every field is optional, so older files
///   load unchanged; for files older than 11 (including 10 files saved by builds without the
///   bins branch) Project::fromJson() fills "modified" from the files on disk and uses it as
///   "added" too (the best known bound), so the date rules of smart bins work on old projects.
///   Older builds refuse version 11 instead of silently dropping colours, flags and metadata.
/// - 12 (audiopage branch): the Audio page's mixer.
///   Audio tracks may carry "mix" ({"strip", "mono", "buses": [bus ids], "automation": "off" |
///   "read" | "touch" | "write", "automationKeys": a ParamSet with "volumeDb" / "pan" curves
///   in timeline frames}); timelines may carry "mixer" ({"buses": [{"id", "name"?, "mono"?,
///   "strip"?}], "output", "nextBusId"}). A strip is {"eq": {"on", "bands": [6 x {"type",
///   "on", "freq", "gain", "q"}]}?, "dynamics": {...}?, "volume"?, "pan"?, "muted"?}
///   (core/MixerJson.h). Every field is optional and defaults to a neutral mixer (main bus
///   only, every track routed to it), so files of versions 1 - 11 load unchanged and play
///   exactly as before; older builds refuse version 12 instead of silently dropping the mix.
/// - 13 (polish4 branch): ranged markers. Timeline and clip markers may carry "duration"
///   (frames, > 1; absent = 1, a single-frame marker). Files of versions 1 - 12 load
///   unchanged; older builds refuse version 13 instead of silently turning ranged markers
///   into single frames.
/// - 14 (guides branch): viewer guides. Timelines may carry "guides" ([{"o": "h" | "v",
///   "pos": timeline frame px}], core/ViewerGuides.h). Files of versions 1 - 13 have none
///   and load unchanged; older builds refuse version 14 instead of silently dropping the
///   guides.
/// - 15 (compcore branch): Compositing page. Clips may carry "composition" (the node graph of
///   core/Composition.h, see compositionToJson()). Files of versions 1 - 14 have none and load
///   unchanged (no clip has a composition); older builds refuse version 15 instead of
///   silently dropping the compositions.
/// - 16 (colorcore branch): Color page. Clips and timelines may carry "grade"
///   ({"nodes": [...], "output": node id}, see gradeToJson()); the project may carry
///   "gallery" (stills: {"id", "name", "created" (ms), "grade", "image" (base64 JPEG)}). Files
///   of versions 1 - 15 have neither and load unchanged (nothing graded, empty gallery); older
///   builds refuse version 16 instead of silently dropping the grades. Without a format bump
///   the project may also carry "galleryExtra" ({"albums": [{"id", "name"}], "memories":
///   [{"i" 0..25, "grade", "image"}]}) and stills may carry "album" (an album id; absent =
///   the first album): the Color page's gallery albums and memories (spec 151). Older builds
///   ignore these keys and show every still in one list.
/// - 17 (bughunt3 branch): starting timecodes and composite modes. Timelines may carry
///   "startTimecode" (frames of the timeline rate, the record timecode of frame 0; absent =
///   00:00:00:00), the project "timelineStart" (the same for new timelines; absent = 0, so
///   older projects keep starting at 00:00:00:00), and a clip's "transform" statics
///   "compositeMode" (blend mode id of core/NodeRegistry.h blendmodes::, absent = normal).
///   Files of versions 1 - 16 load unchanged; older builds refuse version 17 instead of
///   showing every timecode an hour off and compositing every clip as Normal.
/// - 18 (stddefaults branch): standard transitions. The project may carry "stdVideoTransition"
///   and "stdAudioTransition" (effect ids; absent = Cross Dissolve / Cross Fade +3 dB) and
///   "stdTransitionFrames" (frames; absent = follow the Preferences > Editing duration), the
///   transitions Ctrl+T adds. Files of versions 1 - 17 have none and so behave as before;
///   older builds refuse version 18 instead of silently adding other transitions.
/// - 19 (splines branch): keyframe extrapolation. An animated value may carry "pre" / "post"
///   (what happens before the first and after the last key: "loop", "pingPong", "relative",
///   "linear"; absent = "constant") and a key may carry "stepIn". Files of versions 1 - 18 have
///   none and play exactly as before; older builds refuse version 19 instead of silently
///   showing held values where the animation loops.
/// - 20 (matte branch): qualifier modes and Matte Finesse. A node's "qualifier" may carry
///   "mode" ("rgb", "luma", "threeD"), the RGB ranges ("useRed" ... "blueSoft"), the 3D
///   "colors" ([[r, g, b, subtract 0 | 1], ...]) with "colorRange" / "colorSoft", and the Matte
///   Finesse values ("cleanBlack", "cleanWhite", "shrinkGrow", "blurRadius", "inOutRatio",
///   "denoise"). Files of versions 1 - 19 have none and select exactly as before; older builds
///   refuse version 20 instead of silently showing an unfinished matte.
/// - 21 (curvewindow branch): Curve power windows. A window's "shape" may be "curve"; its
///   "points" may be [x, y, inX, inY, outX, outY, smooth] (the older [x, y] still load, as
///   corner points) and it may carry "shapeKeys" ([{"frame", "points"}], the animated shape).
///   Files of versions 1 - 20 have none and load unchanged; older builds refuse version 21
///   instead of silently showing a circle where a curve was drawn.
/// - 22 (agx branch): output tone mapping. The "project" object and each timeline may carry
///   "toneMap" ({"mode": "agx", "look": "punchy" | "golden" | "greyscale"}; absent = none), and a
///   grade node may carry the "agx..." parameters. Files of versions 1 - 21 have none and look
///   exactly as before; older builds refuse version 22 instead of silently showing the
///   untoned picture.
/// - 23 (color warper branch): a grade node may carry "warp" ({"res": 0..2, "hueSat": [...],
///   "chromaLuma": [...]}, the pin displacements) and the "hdr..." parameters of the HDR palette.
///   Files of versions 1 - 22 have none and look exactly as before; older builds refuse version
///   23 instead of silently dropping the warped colours.
///   Optional keys added without a bump (an older build ignores them and loses only the feature): a
///   timeline's "outputBlanking" (the aspect ratio of Timeline > Output Blanking, a number; absent =
///   Off), shown by an older build with the full picture.
///   A media clip's "audioMapping" ({"channelFormat", "left", "right"}: its own audio routing from Clip
///   Attributes opened on the timeline clip; absent = follows the media pool item), shown by an
///   older build with the item's routing.
///   A media pool item's "transcripts" (edit by text: per audio stream the language and the words
///   as [startUs, endUs, text]); an older build ignores them and loses only the text.
/// - 24 (1.13): Fusion clips. A timeline may carry "fusion": true (always with
///   "compound") and "fusionComposition" (the Compositing page graph all instances share), and
///   a media pool item may have the kind "fusion". Files of versions 1 - 23 have none and load
///   unchanged; older builds refuse version 24 instead of listing a Fusion clip as a plain
///   compound clip without its graph.
///   Optional keys added without a bump: a bin linked to a folder carries "folder",
///   "folderRelative", "linkId" and "excluded", its media pool items "linkSize", "linkModified"
///   and, where the pool holds a copy, "linkSource" / "linkSourceRelative". An older build shows
///   ordinary bins.
/// - 25 (color match): grade groups. A timeline may carry "gradeGroups" ([{"id", "name", "pre",
///   "post"}]) and a clip "group", "gradeRemote" and "gradeStash". Files of versions 1 - 24 have
///   none and load unchanged; older builds refuse version 25 instead of dropping the groups. A
///   project without groups and Remote versions is still written as 24, so 0.18.0 can open it.
inline constexpr int kFormatVersion = 25;
inline constexpr int kFormatVersionWithoutGroups = 24;

/// The "toneMap" object of a project or timeline, and back (unknown or missing = none).
[[nodiscard]] QJsonObject toneMapToJson(const ToneMap& map);
[[nodiscard]] ToneMap toneMapFromJson(const QJsonObject& o);
/// The "colorManagement" object of a project or timeline, and back (absent = unmanaged with the
/// default spaces; it is written only when something differs from that).
[[nodiscard]] QJsonObject colorManagementToJson(const cm::ColorManagement& management);
[[nodiscard]] cm::ColorManagement colorManagementFromJson(const QJsonObject& o);

/// Encodes one keyframe: {"frame", "value"} plus "in" / "out" / "hold" when not default.
[[nodiscard]] QJsonObject keyframeToJson(const Keyframe& key);
/// Decodes keyframeToJson() (a version-1 "interp" field is ignored here; see paramSetFromJson).
[[nodiscard]] Keyframe keyframeFromJson(const QJsonObject& json);
/// Encodes a key handle: the mode string, or an object for Free handles.
[[nodiscard]] QJsonValue keyHandleToJson(const KeyHandle& handle);
/// Decodes keyHandleToJson(); anything unknown yields a Linear handle.
[[nodiscard]] KeyHandle keyHandleFromJson(const QJsonValue& json);

/// Encodes a ParamSet as {"values": {...}, "statics": {...}}.
[[nodiscard]] QJsonObject paramSetToJson(const ParamSet& params);
/// Decodes a ParamSet; unknown or malformed entries are skipped.
[[nodiscard]] ParamSet paramSetFromJson(const QJsonObject& json);

/// Encodes a static parameter value (bool, number, string, QColor → {"color": "#aarrggbb"}).
[[nodiscard]] QJsonValue variantToJson(const QVariant& value);
/// Decodes a value written by variantToJson().
[[nodiscard]] QVariant variantFromJson(const QJsonValue& json);

/// Writes @p path into @p o: "points" (a static shape) or "shapeKeys" (shape keyframes).
void animatedPathToJson(const AnimatedPath& path, QJsonObject& o);
/// Reads animatedPathToJson() from @p o into @p path.
void animatedPathFromJson(const QJsonObject& o, AnimatedPath& path);

/// Encodes a composition (core/Composition.h): {"nodes": [...], "notes": [...],
/// "mediaOut", "nextId", "view": {...}}. Each node: {"id", "type", "name", "pos": [x, y],
/// "enabled" (false only), "locked" (true only), "params", "inputs": {port: [node, output]},
/// "mediaId", "points" / "shapeKeys"}. With @p pictureOnly the parts that cannot change the
/// picture (node positions and names, notes, view state) are left out (render cache keys).
[[nodiscard]] QJsonObject compositionToJson(const Composition& comp, bool pictureOnly = false);
/// Decodes compositionToJson(). Repairs damaged data: duplicate or zero node ids are dropped,
/// links to missing nodes are disconnected, nextId is raised above every id, and a missing
/// MediaOut reference points to the first "media_out" node (if any).
[[nodiscard]] Composition compositionFromJson(const QJsonObject& json);
/// Encodes the nodes @p nodes on their own (Compositing page copy / paste clipboard).
[[nodiscard]] QJsonArray compNodesToJson(const QVector<CompNode>& nodes);
/// Decodes compNodesToJson().
[[nodiscard]] QVector<CompNode> compNodesFromJson(const QJsonArray& json);

/// Encodes Clip Attributes (only the fields that differ from the defaults).
[[nodiscard]] QJsonObject attributesToJson(const ClipAttributes& attributes);
/// Decodes attributesToJson(); missing fields keep their defaults.
[[nodiscard]] ClipAttributes attributesFromJson(const QJsonObject& json);

/// Encodes a grade (format 16; core/GradeSerialization.cpp): nodes {"id", "type" ("corrector"
/// | "parallel" | "layer" | "keymixer" | "splitter" | "combiner" | "compound" | "alphaoutput"),
/// "inputs" (node ids, 0 = the grade's input; a Key Mixer's are key sources), "pos": [x, y],
/// and only when not default: "ports" (output port of the node each input reads, Splitter
/// outputs 0 - 2), "keyInput" / "keyInputInvert" (key link into a corrector or the Alpha
/// Output), "keyGains" / "keyInverts" (Key Mixer, per input), "compound" (id of the Compound
/// node the node belongs to), "innerOutput" (Compound: the member that leaves it; no format
/// bump: the keys are optional, so files without them load as before and an older build reads
/// the new node types as correctors), "label", "enabled", "params" (ParamSet of gradekeys), "curves" ({"luma" |
/// "red" | "green" | "blue" | "hueHue" | "hueSat" | "hueLum" | "lumSat" | "satSat": [[x, y],
/// ...]}), "qualifier" (GradeQualifier fields), "windows" ([{"id", "shape", "enabled",
/// "invert", "params", "points": [[x, y], ...]}]), "track" ({"first", "pivot", "pan", "tilt",
/// "zoom", "rotate", "perspective", "samples": dx, dy, sx, sy, rot per frame}), "lut" (path),
/// "lutInterp" ("trilinear")}.
[[nodiscard]] QJsonObject gradeToJson(const ClipGrade& grade);
/// Decodes gradeToJson(); malformed nodes are dropped, ids repaired (unique, non-zero).
[[nodiscard]] ClipGrade gradeFromJson(const QJsonObject& json);

/// Encodes one clip (also used for copy/paste).
[[nodiscard]] QJsonObject clipToJson(const ClipData& clip);
/// Decodes one clip; missing fields keep their defaults.
[[nodiscard]] ClipData clipFromJson(const QJsonObject& json);

/// Encodes a complete timeline.
[[nodiscard]] QJsonObject timelineToJson(const TimelineData& data);
/// Decodes a timeline and repairs whatever breaks the invariants (editops::repairTimeline():
/// overlaps, duplicate ids, clips without length ...) instead of refusing it; each repair is
/// described in @p repairs (appended) and logged. Returns false with a message in @p error only
/// if the data is unusable (resolution / frame rate out of range).
[[nodiscard]] bool timelineFromJson(const QJsonObject& json, TimelineData& out, QString* error,
    QStringList* repairs = nullptr);

/// Encodes a media probe result.
[[nodiscard]] QJsonObject mediaInfoToJson(const media::MediaInfo& info);
/// Decodes a media probe result.
[[nodiscard]] media::MediaInfo mediaInfoFromJson(const QJsonObject& json);

/// Encodes the media pool. Paths are stored absolute plus relative to @p projectDir so a moved
/// project folder still finds its media.
[[nodiscard]] QJsonObject mediaPoolToJson(const MediaPoolState& state, const QDir& projectDir);
/// Decodes the media pool, preferring the relative path when the absolute one is missing.
[[nodiscard]] MediaPoolState mediaPoolFromJson(const QJsonObject& json, const QDir& projectDir);

} // namespace kk::serialization
