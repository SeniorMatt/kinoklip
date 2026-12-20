# Arch User Repository: kinoklip-bin

`kinoklip-bin/` holds the files of the AUR package `kinoklip-bin`: the release AppImage, extracted
to `/opt/kinoklip`, with a `/usr/bin/kinoklip` launcher, the menu entry, MIME type, icons and
licence. It is not published yet.

## Test it before publishing

Needs an Arch system or container; `makepkg` must not run as root.

```sh
cd packaging/aur/kinoklip-bin
makepkg -f          # downloads the AppImage, checks its sha256, builds the package
namcap PKGBUILD *.pkg.tar.zst
sudo pacman -U kinoklip-bin-*.pkg.tar.zst
kinoklip --version
```

## Publish the first time

1. Make an account on https://aur.archlinux.org and add an SSH public key to the profile.
2. Clone the empty package repository, copy the files, make `.SRCINFO` and push:

```sh
git clone ssh://aur@aur.archlinux.org/kinoklip-bin.git aur-kinoklip-bin
cp packaging/aur/kinoklip-bin/PKGBUILD aur-kinoklip-bin/
cd aur-kinoklip-bin
makepkg --printsrcinfo > .SRCINFO
git add PKGBUILD .SRCINFO
git commit -m "kinoklip-bin X.Y.Z"
git push
```

## Update on each release

1. Run `scripts/bump_version.py --packages` in this repository. It writes the newest version and
   its checksums into `PKGBUILD`, `.SRCINFO` and the Nix package.
2. Test with `makepkg -f`.
3. Copy `PKGBUILD` and `.SRCINFO` into the AUR clone, commit and push. Keep a copy of both in this
   folder so the repository stays the source of truth.

`epoch=1` is there because the numbers went down from 1.17 to 0.18: pacman sees the update only with it.
