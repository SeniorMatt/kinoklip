# Camera tracker: the solver

Issue #97 asks for a 3D camera tracker: from a normal video, find how the camera moved, so that
3D text and pictures can be placed in the scene.

## The choice: our own solver, no new dependency

Two ways were considered.

**libmv with Ceres** (what Blender uses). The licences fit (libmv MIT / GPL-2.0-or-later, Ceres
BSD-3-Clause, with Eigen MPL-2.0). The problem is shipping it:

- libmv is not a library anyone packages. It lives inside Blender's source tree
  (`intern/libmv`, about 30 000 lines with its own third-party pieces) and would be vendored and
  kept in step by us.
- Ceres needs Eigen and, depending on the build, glog and gflags. Arch, Fedora, Debian, MSYS2,
  nixpkgs and Homebrew package it, at different versions; the AppImage and the Windows build
  would carry it, and the Flatpak and Nix builds (no network) would need new modules.
- Building Ceres from source adds minutes to every job on each of those platforms, ARM most.

**Our own solver.** The problem a video editor has to solve is narrow: one camera, one lens,
frames in order, a few hundred tracks and some dozens of keyframes. For that the standard methods
(Hartley and Zisserman) are small: a symmetric eigen solver, the eight point algorithm in RANSAC,
linear triangulation and Levenberg-Marquardt bundle adjustment with the Schur complement. The
reduced system is a few hundred unknowns, which a dense Cholesky solves at once, so neither a
sparse solver nor a linear algebra library is needed. Eigen was considered too and left out: the
3x3 and small dense routines we need are about 200 lines.

So the solver is ours, plain C++ in `src/compositing/tracking/camera/`, and builds wherever
Kinoklip builds (Linux x86-64 and ARM, Windows, Flatpak, Nix, later macOS) with nothing added.
If it ever falls short on real footage, Ceres can replace the bundle step alone.

Read for the approach, no code copied: Blender's libmv (`libmv/simple_pipeline`: keyframe
selection, the intersect / resect pipeline, the modal solver for tripod shots).

## How a shot is solved

1. Features: one corner per grid cell (Shi-Tomasi), followed by pyramidal Lucas-Kanade with a
   forward-backward check, over all frames forward and then backward.
2. Keyframes by how far the features moved.
3. As a tripod shot: rotation only, one centre.
4. As a moving camera: two keyframes with parallax start it (eight point RANSAC, and bundled
   guesses for flat scenes), the other keyframes are resected and new points triangulated, then
   everything is bundled, bad tracks are dropped and it is bundled again.
5. If turning alone explains the shot as well as moving does, it is reported as a tripod pan.
6. Every frame is resected on the final points.

The focal length is searched from several starting values and refined; the first radial
distortion term k1 can be refined.

## Limits

- One focal length for the shot: zooms are not supported.
- A camera that only translates, without turning at all, does not show its focal length (depth
  and focal length can stand for each other). The given value is kept and the user is told.
- The tracks are in the clip's frames: changing the clip's speed after tracking needs tracking
  again. Trimming and splitting do not.
- No rolling shutter model.
