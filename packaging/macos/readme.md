# macOS packaging (preview)

`.github/workflows/macos.yml` builds an Apple silicon app on GitHub's `macos-15` Mac. Qt, FFmpeg and the other libraries
come from Homebrew. There is no Intel build: Homebrew has no ready packages for Intel Macs any more, so GitHub's free
Intel runner would have to compile Qt and FFmpeg first.

- `scripts/package_macos.sh <build> <version> <out>` makes the dmg: icon, Qt frameworks (`macdeployqt`), the other
  libraries (`dylibbundler`), the probe helper programs, `share/kinoklip`, an ad-hoc signature. The oldest macOS it starts
  on is the one the Homebrew libraries were built for; the script writes it into `Info.plist`.
- `scripts/macos_smoke.sh <dmg> <out>` starts that app: `--version`, a screenshot of every page, two renders.
- The nightly publishes `KinoklipNightly-macos-arm64.dmg`. If macOS fails, the other platforms are published without it.

## Differences from Linux
- Settings are ini files in `~/.config/kinoklip/`.
- Hardware decoding and encoding use VideoToolbox, with the processor as the fallback.
- Audio plugins: no LV2; CLAP plugins packed as macOS bundles are not found yet.
- No ONNX Runtime, so the features that need it are missing.
- No self-update.

## Not done
- Intel Macs (see above).
- Signing and notarization, below.

## What a paid Apple Developer account would add (99 USD a year)
- A "Developer ID Application" certificate to sign the app, and notarization by Apple. People could then open Kinoklip
  normally, without the "cannot check this app" message and the Open Anyway step.
- The steps: sign the libraries, helpers and app with `codesign --options runtime --timestamp --sign "Developer ID
  Application: ..."`, make the dmg, sign it, `xcrun notarytool submit <dmg> --wait`, `xcrun stapler staple <dmg>`. The
  certificate and the notarization key would be secrets of the repository.
- It does not put the app in the Mac App Store; that has its own rules.
