# yabridge for Ubuntu

Tormix plays Windows VST3 plug-ins on Linux through [yabridge](https://github.com/robbert-vdh/yabridge).
Its last release, 5.1.1, takes no mouse clicks in plug-in windows with Wine 9.22 and newer; the
fix is on yabridge's master branch, not released yet. So we build master ourselves: TriOS for Arch
(`vendor/yabridge` in the TriOS project, in the `[trios]` repo), these scripts for Ubuntu 26.04
and newer, in the APT repo at repo.trisec.no.

```sh
./build-deb.sh            # master as it is now (or: ./build-deb.sh <commit or tag>), in an ubuntu:26.04 container
./publish-deb.sh          # out/latest to https://repo.trisec.no (../publish-deb.sh; needs .env at the top of the repository: copy .env.example)
```

`build-deb.sh` writes `yabridge` and `yabridgectl` `.deb`s and the complete source
(`yabridge-<version>-source.tar.gz`, for the GPL) to `out/<version>/`. The version names the
commit: `5.1.1+git72.g7529c2d6-1` is 72 commits after 5.1.1. A real release (5.1.2, 5.2) is a
higher version and replaces it, so this goes away once yabridge releases the fix. A new
build of the same commit needs `DEB_REVISION=2`.

`publish-deb.sh` hands them to `../publish-deb.sh`, which adds them with reprepro inside the
repo's updater container (which holds the signing key) and puts the source at `https://repo.trisec.no/sources/yabridge/`.
It won't replace a newer version, and sources stay there.

On Ubuntu, with the repo added (as for ironkey):

```sh
sudo apt install yabridge            # pulls yabridgectl; Wine from Ubuntu or WineHQ
yabridgectl add "$HOME/.wine/drive_c/Program Files/Common Files/VST3"
yabridgectl sync                     # bridges in ~/.vst3/yabridge, which Tormix finds
```

The `yabridge` package takes Ubuntu's own Wine (10.0 in 26.04) or WineHQ's
(`winehq-staging`, `-devel`, `-stable`).
