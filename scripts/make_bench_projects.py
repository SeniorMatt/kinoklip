#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Write Kinoklip benchmark project files (.kkproj, formatVersion 24)."""
import json
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MEDIA_DIR = os.path.join(ROOT, "tests", "data", "generated", "perf")
FORMAT_VERSION = 24
SINE = "bench_sine.wav"


def run(cmd):
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def ffprobe(path):
    out = subprocess.check_output([
        "ffprobe", "-v", "error", "-show_entries",
        "format=duration,format_name:stream=codec_type,codec_name,width,height,"
        "r_frame_rate,channels,sample_rate", "-of", "json", path])
    return json.loads(out)


def probe_info(path):
    data = ffprobe(path)
    streams = data.get("streams", [])
    video = next((s for s in streams if s.get("codec_type") == "video"), None)
    audio = next((s for s in streams if s.get("codec_type") == "audio"), None)
    fmt = data.get("format", {})
    duration = int(round(float(fmt.get("duration", 0)) * 1_000_000))
    containers = fmt.get("format_name", "").split(",")
    suffix = os.path.splitext(path)[1].lstrip(".").lower()
    container = suffix if suffix in containers else (containers[0] if containers else "")
    fr = video.get("r_frame_rate", "0/1") if video else "0/1"
    num, den = (int(x) for x in fr.split("/"))
    return {
        "valid": True,
        "error": "",
        "hasVideo": video is not None,
        "hasAudio": audio is not None,
        "isStillImage": False,
        "width": int(video.get("width", 0)) if video else 0,
        "height": int(video.get("height", 0)) if video else 0,
        "rotation": 0,
        "frameRate": {"num": num, "den": den},
        "durationUs": duration,
        "audioChannels": int(audio.get("channels", 0)) if audio else 0,
        "audioSampleRate": int(audio.get("sample_rate", 0)) if audio else 0,
        "videoCodec": video.get("codec_name", "") if video else "",
        "audioCodec": audio.get("codec_name", "") if audio else "",
        "container": container,
    }


def ensure_prores():
    """10 s ProRes 422 HQ 1080p60 made from the screen clip (ProRes playback/export source)."""
    path = os.path.join(MEDIA_DIR, "prores_1080p60.mov")
    if not os.path.isfile(path):
        run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-t", "10",
             "-i", os.path.join(MEDIA_DIR, "screen_1080p60.mp4"), "-c:v", "prores_ks",
             "-profile:v", "3", "-pix_fmt", "yuv422p10le", "-an", path])
    return path


def ensure_sine():
    path = os.path.join(MEDIA_DIR, SINE)
    if not os.path.isfile(path):
        run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", "-y",
             "-f", "lavfi", "-i", "sine=frequency=440:duration=10:sample_rate=48000",
             "-ac", "2", "-c:a", "pcm_s16le", path])
    return path


def prop(base):
    return {"base": base}


def keys(*pairs):
    return {"values": {k: prop(v) for k, v in pairs}}


def color(hex_rgb):
    return {"color": hex_rgb}


def media_item(item_id, path, out_dir):
    return {
        "id": item_id,
        "path": path,
        "relativePath": os.path.relpath(path, out_dir),
        "name": os.path.basename(path),
        "binId": "",
        "info": probe_info(path),
    }


def media_clip(cid, media_id, name, start, duration, source_dur_us,
               source_in_us=0, speed=None, process=None):
    clip = {
        "id": cid,
        "kind": "media",
        "mediaId": media_id,
        "name": name,
        "start": start,
        "duration": duration,
        "sourceInUs": source_in_us,
        "sourceDurationUs": source_dur_us,
        "enabled": True,
    }
    if speed is not None:
        clip["retime"] = {
            "speed": speed,
            "process": process or "nearest",
            "pitchCorrection": True,
        }
    return clip


def title_params(text, size=72, pos_y=0.5):
    return {
        "values": {
            "size": prop(size),
            "textPosX": prop(0.5),
            "textPosY": prop(pos_y),
            "tracking": prop(0),
            "lineSpacing": prop(100),
            "outlineWidth": prop(0),
        },
        "statics": {
            "text": text,
            "font": "Sans Serif",
            "bold": False,
            "italic": False,
            "underline": False,
            "align": "center",
            "color": color("#ffffffff"),
            "outlineColor": color("#ff000000"),
            "shadow": False,
            "bgEnabled": False,
        },
    }


def title_clip(cid, name, text, start, duration, size=64, pos_y=0.5):
    return {
        "id": cid,
        "kind": "title",
        "name": name,
        "start": start,
        "duration": duration,
        "sourceInUs": 0,
        "sourceDurationUs": 0,
        "enabled": True,
        "title": title_params(text, size, pos_y),
    }


def track(tid, name, clips, mix=None):
    t = {
        "id": tid,
        "name": name,
        "enabled": True,
        "locked": False,
        "muted": False,
        "solo": False,
        "autoSelect": True,
        "height": 0,
        "clips": clips,
    }
    if mix is not None:
        t["mix"] = mix
    return t


def project(name, width, height, fps_num, items, video_tracks, audio_tracks):
    fps = {"num": fps_num, "den": 1}
    timeline = {
        "uid": 1,
        "name": "Timeline 1",
        "fps": fps,
        "width": width,
        "height": height,
        "markIn": -1,
        "markOut": -1,
        "nextId": 100000,
        "markers": [],
        "videoTracks": video_tracks,
        "audioTracks": audio_tracks,
    }
    return {
        "formatVersion": FORMAT_VERSION,
        "generator": "Kinoklip benchmark generator",
        "project": {
            "name": name,
            "width": width,
            "height": height,
            "fps": fps,
            "retimeProcess": "nearest",
            "timelineStart": 0,
        },
        "mediaPool": {"bins": [], "items": items},
        "timelines": [timeline],
        "activeTimeline": 1,
        "tabs": [1],
        "timelineViews": [{
            "uid": 1, "playhead": 0, "pixelsPerFrame": 10.0,
            "scrollX": 0, "scrollY": 0, "dividerShift": 0, "audioHidden": False,
        }],
        "mediaLinks": [],
        "cacheSettings": {},
    }


def write_project(out_dir, scenario, data):
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, scenario + ".kkproj")
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2)
        f.write("\n")
    return path


def grade_node(nid, pos, params=None, curves=None):
    n = {
        "id": nid,
        "type": "corrector",
        "pos": [pos, 0],
        "inputs": [nid - 1],
    }
    if params:
        n["params"] = params
    if curves:
        n["curves"] = curves
    return n


def comp_node(nid, ntype, name, pos, params=None, inputs=None):
    n = {
        "id": nid,
        "type": ntype,
        "name": name,
        "pos": [pos * 2.0, 0.0],
    }
    if params:
        n["params"] = params
    if inputs:
        n["inputs"] = inputs
    return n


def main():
    out_dir = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build-perf/bench")
    os.makedirs(out_dir, exist_ok=True)
    screen = os.path.join(MEDIA_DIR, "screen_1080p60.mp4")
    hevc = os.path.join(MEDIA_DIR, "hevc_2160p30.mp4")
    sine = ensure_sine()
    screen_info = probe_info(screen)
    hevc_info = probe_info(hevc)
    sine_info = probe_info(sine)

    screen_item = media_item("media-screen", screen, out_dir)
    hevc_item = media_item("media-hevc", hevc, out_dir)
    sine_item = media_item("media-sine", sine, out_dir)

    screen_dur = screen_info["durationUs"]
    hevc_dur = hevc_info["durationUs"]
    sine_dur = sine_info["durationUs"]
    screen_name = os.path.basename(screen)
    hevc_name = os.path.basename(hevc)
    sine_name = os.path.basename(sine)

    prores = ensure_prores()
    prores_info = probe_info(prores)
    prores_item = media_item("media-prores", prores, out_dir)
    prores_name = os.path.basename(prores)

    scenarios = []

    # prores: ProRes 422 HQ 1080p60 clip, played and re-exported.
    clips = [media_clip(15, "media-prores", prores_name, 0, 600, prores_info["durationUs"])]
    scenarios.append(("prores", project(
        "bench prores", 1920, 1080, 60, [prores_item],
        [track(1, "V1", clips)], [])))

    # plain: four cuts of the screen clip on V1.
    clips = [
        media_clip(10 + i, "media-screen", screen_name, i * 150, 150,
                   screen_dur, source_in_us=min(i * 2_500_000, screen_dur - 2_500_000))
        for i in range(4)
    ]
    scenarios.append(("plain", project(
        "bench plain", 1920, 1080, 60, [screen_item],
        [track(1, "V1", clips)], [])))

    # hevc4k: one 4K HEVC clip on a 3840x2160 30 fps timeline.
    clips = [media_clip(20, "media-hevc", hevc_name, 0, 300, hevc_dur)]
    scenarios.append(("hevc4k", project(
        "bench hevc4k", 3840, 2160, 30, [hevc_item],
        [track(1, "V1", clips)], [])))

    # reverse: constant speed -1, source starts at the end of the played span.
    clips = [media_clip(30, "media-screen", screen_name, 0, 600, screen_dur,
                        source_in_us=10_000_000, speed=-1.0, process="nearest")]
    scenarios.append(("reverse", project(
        "bench reverse", 1920, 1080, 60, [screen_item],
        [track(1, "V1", clips)], [])))

    # speed2x: plain frame retime (optical flow off).
    clips = [media_clip(40, "media-screen", screen_name, 0, 600, screen_dur,
                        source_in_us=0, speed=2.0, process="nearest")]
    scenarios.append(("speed2x", project(
        "bench speed2x", 1920, 1080, 60, [screen_item],
        [track(1, "V1", clips)], [])))

    # speed05x: half speed, plain frame retime.
    clips = [media_clip(50, "media-screen", screen_name, 0, 600, screen_dur,
                        source_in_us=0, speed=0.5, process="nearest")]
    scenarios.append(("speed05x", project(
        "bench speed05x", 1920, 1080, 60, [screen_item],
        [track(1, "V1", clips)], [])))

    # titles: plain clip on V1, three title clips overlaid on V2..V4.
    v1 = track(1, "V1", [media_clip(60, "media-screen", screen_name, 0, 600,
                                   screen_dur)])
    titles = [
        track(2, "V2", [title_clip(61, "Title 1", "Benchmark", 0, 600, 96, 0.75)]),
        track(3, "V3", [title_clip(62, "Title 2", "Lower Third", 30, 540, 56, 0.2)]),
        track(4, "V4", [title_clip(63, "Title 3", "Kinoklip", 60, 480, 72, 0.5)]),
    ]
    scenarios.append(("titles", project(
        "bench titles", 1920, 1080, 60, [screen_item],
        [v1] + titles, [])))

    # color: one clip with four serial corrector nodes.
    nodes = [
        grade_node(1, 0, keys(
            ("liftR", 0.02), ("liftG", 0.01), ("liftB", -0.01),
            ("gammaR", 1.05), ("gammaG", 1.0), ("gammaB", 0.97),
            ("gainR", 1.08), ("gainG", 1.04), ("gainB", 0.98))),
        grade_node(2, 2, keys(("saturation", 1.25))),
        grade_node(3, 4, curves={
            "luma": [[0.0, 0.0], [0.25, 0.22], [0.75, 0.78], [1.0, 1.0]],
            "red": [[0.0, 0.0], [0.5, 0.52], [1.0, 1.0]],
        }),
        grade_node(4, 6, keys(
            ("temperature", 0.05), ("tint", 0.02),
            ("contrast", 1.06), ("pivot", 0.435), ("mix", 1.0))),
    ]
    color_clip = media_clip(70, "media-screen", screen_name, 0, 600, screen_dur)
    color_clip["grade"] = {"nodes": nodes, "output": 4}
    scenarios.append(("color", project(
        "bench color", 1920, 1080, 60, [screen_item],
        [track(1, "V1", [color_clip])], [])))

    # fusion: compositing graph with blur -> transform -> merge(text) -> media_out.
    comp_nodes = [
        comp_node(1, "media_in", "MediaIn1", 0),
        comp_node(2, "fx:gaussian_blur", "Blur1", 1,
                  params=keys(("radius", 8.0)),
                  inputs={"input": [1, 0]}),
        comp_node(3, "transform", "Transform1", 2,
                  params=keys(("centerX", 0.5), ("centerY", 0.5), ("size", 0.9),
                              ("aspect", 1.0), ("angle", 4.0),
                              ("pivotX", 0.5), ("pivotY", 0.5)),
                  inputs={"input": [2, 0]}),
        None,  # Text1 is filled in below with a proper param set.
        comp_node(5, "merge", "Merge1", 4,
                  params={
                      "values": {
                          "opacity": prop(1.0), "subAdd": prop(0.0),
                          "alphaGain": prop(1.0), "burnIn": prop(0.0),
                          "centerX": prop(0.5), "centerY": prop(0.5),
                      },
                      "statics": {"blendMode": "normal", "operation": "over"},
                  },
                  inputs={"background": [3, 0], "foreground": [4, 0]}),
        comp_node(6, "media_out", "MediaOut1", 5, inputs={"input": [5, 0]}),
    ]
    # Replace the placeholder Text node with a proper Text node parameter set.
    comp_nodes[3] = {
        "id": 4,
        "type": "text",
        "name": "Text1",
        "pos": [4.0, 0.0],
        "params": {
            "values": {
                "fontSize": prop(96.0),
                "centerX": prop(0.5),
                "centerY": prop(0.25),
                "angle": prop(0.0),
                "writeOnStart": prop(0.0),
                "writeOnEnd": prop(1.0),
                "textTracking": prop(0.0),
                "lineSpacing": prop(100.0),
                "outlineWidth": prop(0.0),
            },
            "statics": {
                "text": "Kinoklip Fusion",
                "font": "Sans Serif",
                "bold": True,
                "italic": False,
                "underline": False,
                "strikethrough": False,
                "color": color("#ffffffff"),
                "outlineColor": color("#ff000000"),
                "shadow": False,
                "layoutType": "point",
                "justify": "center",
                "justifyV": "center",
            },
        },
    }
    fusion_clip = media_clip(80, "media-screen", screen_name, 0, 600, screen_dur)
    fusion_clip["composition"] = {
        "nodes": comp_nodes,
        "mediaOut": 6,
        "nextId": 7,
        "view": {"centre": [0.0, 0.0], "zoom": 1.0, "left": 0, "right": 6},
    }
    scenarios.append(("fusion", project(
        "bench fusion", 1920, 1080, 60, [screen_item],
        [track(1, "V1", [fusion_clip])], [])))

    # effects: one clip with three built-in video effects.
    effects_clip = media_clip(90, "media-screen", screen_name, 0, 600, screen_dur)
    effects_clip["effects"] = [
        {"id": 1001, "type": "gaussian_blur", "enabled": True,
         "params": keys(("radius", 8.0))},
        {"id": 1002, "type": "sharpen", "enabled": True,
         "params": keys(("amount", 60.0), ("radius", 1.5))},
        {"id": 1003, "type": "glow", "enabled": True,
         "params": {
             "values": {
                 "threshold": prop(70.0), "radius": prop(20.0),
                 "intensity": prop(100.0),
             },
             "statics": {"color": color("#ffffffff")},
         }},
    ]
    scenarios.append(("effects", project(
        "bench effects", 1920, 1080, 60, [screen_item],
        [track(1, "V1", [effects_clip])], [])))

    # audio: screen clip on V1, sine wav on A1 and A2 with EQ + compressor on each track.
    def audio_fx(fx_id, fx_type, vals):
        return {"id": fx_id, "type": fx_type, "enabled": True,
                "params": keys(*vals)}

    def eq_params(lo, mid, hi):
        return [("low_gain_db", lo), ("low_freq_hz", 100.0),
                ("mid_gain_db", mid), ("mid_freq_hz", 1000.0), ("mid_q", 1.0),
                ("high_gain_db", hi), ("high_freq_hz", 8000.0)]

    comp_params = [("threshold_db", -20.0), ("ratio", 4.0),
                   ("attack_ms", 5.0), ("release_ms", 120.0), ("makeup_db", 0.0)]
    a1 = track(51, "A1",
               [media_clip(95, "media-sine", sine_name, 0, 600, sine_dur)],
               mix={"effects": [
                   audio_fx(2001, "audio_eq", eq_params(2.0, 0.0, 1.5)),
                   audio_fx(2002, "audio_compressor", comp_params),
               ]})
    a2 = track(52, "A2",
               [media_clip(96, "media-sine", sine_name, 0, 600, sine_dur)],
               mix={"effects": [
                   audio_fx(2003, "audio_eq", eq_params(-1.5, 1.0, 0.0)),
                   audio_fx(2004, "audio_compressor",
                            [("threshold_db", -18.0), ("ratio", 3.0),
                             ("attack_ms", 10.0), ("release_ms", 150.0),
                             ("makeup_db", 1.0)]),
               ]})
    v1_audio = track(1, "V1", [media_clip(94, "media-screen", screen_name,
                                         0, 600, screen_dur)])
    scenarios.append(("audio", project(
        "bench audio", 1920, 1080, 60, [screen_item, sine_item],
        [v1_audio], [a1, a2])))

    written = []
    for name, data in scenarios:
        written.append((name, write_project(out_dir, name, data)))

    # Validate with build-perf/kinoklip when it exists.
    binary = os.path.join(ROOT, "build-perf", "kinoklip")
    scratch = "/tmp/claude-1000/s/316760661579/scratchpad"
    env = dict(os.environ)
    env["QT_QPA_PLATFORM"] = "offscreen"
    results = []
    have_binary = os.path.isfile(binary)
    if have_binary:
        os.makedirs(scratch, exist_ok=True)
    for name, path in written:
        ok = False
        if have_binary:
            png = os.path.join(scratch, name + ".png")
            r = subprocess.run([binary, "--render-frame", path, "60", png],
                               env=env, stdout=subprocess.DEVNULL,
                               stderr=subprocess.PIPE, text=True)
            ok = r.returncode == 0 and os.path.isfile(png)
            if not ok:
                print("validation failed for %s: %s" % (name, r.stderr.strip()),
                      file=sys.stderr)
        results.append((name, path, ok))
    print("scenario\tfile\tvalidated")
    for name, path, ok in results:
        print("%s\t%s\t%s" % (name, path, "yes" if ok else "no"))


if __name__ == "__main__":
    main()
