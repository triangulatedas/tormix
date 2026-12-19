#!/usr/bin/env bash
# Builds yabridge and yabridgectl as .deb packages for Ubuntu 26.04 and newer, from
# yabridge's master branch (or the commit or tag given), in an ubuntu:26.04 container.
# yabridge 5.1.1 takes no mouse clicks in plug-in windows with Wine 9.22 and newer; the fix is
# on master, not released yet. TriOS builds the same for Arch (vendor/yabridge in TriOS).
#
#   ./build-deb.sh              # master as it is now
#   ./build-deb.sh 7529c2d6     # a commit or a tag
#
# Writes to out/<version>/ (out/latest points to it):
#   yabridge_<version>_amd64.deb, yabridgectl_<version>_amd64.deb
#   yabridge-<version>-source.tar.gz: the complete source (yabridge, its meson subprojects,
#     the Rust crates yabridgectl is built from, and this script), for the GPL.
# The version holds the commit: 5.1.1+git72.g7529c2d6-1 is 72 commits after 5.1.1. A
# release of yabridge (5.1.2, 5.2) is a higher version and replaces it.
# ./publish-deb.sh puts the packages in the APT repo at repo.trisec.no.
#
# Settings, in .env here or at the top of the Tormix repository (not in git; copy the
# repository's .env.example), or the environment:
#   DEB_MAINTAINER   the packages' Maintainer field (default: Triangulated <apt@trisec.no>)
#   DEB_REVISION     the Debian revision, for a new build of the same commit (default 1)
#   UBUNTU_IMAGE     the container image (default ubuntu:26.04)
# Needs docker.
set -euo pipefail

die() {
	echo "build-deb.sh: $*" >&2
	exit 1
}

# ---------- in the container ----------
if [[ ${1:-} == --inside ]]; then
	ref=${YABRIDGE_REF:-master}
	export DEBIAN_FRONTEND=noninteractive
	echo "==> Build tools"
	apt-get update -qq
	apt-get install -y -qq --no-install-recommends ca-certificates git meson ninja-build cmake pkg-config \
		g++ cargo rustc wine wine64-tools libwine-dev libxcb1-dev libdbus-1-dev dpkg-dev binutils >/dev/null

	echo "==> yabridge at $ref"
	git clone -q https://github.com/robbert-vdh/yabridge.git /build/yabridge
	cd /build/yabridge
	git -c advice.detachedHead=false checkout -q "$ref"
	commit=$(git rev-parse HEAD)
	# 5.1.1-72-g7529c2d6 (after a tag) or 5.1.1 (at it)
	described=$(git describe --tags --long --match '[0-9]*')
	[[ $described =~ ^(.+)-([0-9]+)-g([0-9a-f]+)$ ]] || die "can't read the version from '$described'"
	if [[ ${BASH_REMATCH[2]} == 0 ]]; then
		upstream=${BASH_REMATCH[1]}
	else
		upstream="${BASH_REMATCH[1]}+git${BASH_REMATCH[2]}.g${BASH_REMATCH[3]}"
	fi
	version="$upstream-${DEB_REVISION:-1}"
	echo "    commit $commit, version $version"

	echo "==> Sources: meson subprojects and Rust crates"
	meson subprojects download >/dev/null
	meson subprojects packagefiles --apply >/dev/null
	# The crates in the tree, so the source tarball holds what was built.
	mkdir -p .cargo
	cargo vendor --locked --quiet vendor >.cargo/config.toml

	# What went in, for BUILD-INFO.
	{
		echo "yabridge $commit ($described), https://github.com/robbert-vdh/yabridge"
		for s in subprojects/*/; do
			s=${s%/}
			[[ $s == subprojects/packagecache || $s == subprojects/packagefiles ]] && continue
			if [[ -e $s/.git ]]; then
				echo "${s#subprojects/} $(git -C "$s" rev-parse HEAD) ($(git -C "$s" remote get-url origin))"
			else
				echo "${s#subprojects/} (from its wrap file)"
			fi
		done
		echo "built on $(. /etc/os-release && echo "$PRETTY_NAME") with $(winegcc --version 2>/dev/null | head -1 || echo winegcc),"
		echo "  Wine $(dpkg-query -W -f '${Version}' libwine-dev), $(rustc --version)"
	} >/build/BUILD-INFO
	cat /build/BUILD-INFO

	echo "==> Source tarball"
	src="yabridge-$version-source"
	mkdir -p /build/out
	# These scripts in it too, in a folder of their own: they say how the packages were built.
	mkdir ubuntu-packaging
	cp /pkg/build-deb.sh /pkg/publish-deb.sh /pkg/README.md /build/BUILD-INFO ubuntu-packaging/
	tar -C /build --exclude-vcs --exclude=yabridge/build --exclude=yabridge/target \
		--transform "s|^yabridge|$src|" -czf "/build/out/$src.tar.gz" yabridge
	rm -r ubuntu-packaging

	echo "==> Build"
	# 64-bit plug-ins only, as on TriOS.
	meson setup build --cross-file cross-wine.conf --buildtype=release --unity=on --unity-size=1000 \
		-Dbitbridge=false --wrap-mode=nodownload | tail -n 25
	ninja -C build
	cargo build --frozen --release --quiet -p yabridgectl

	echo "==> Packages"
	libdir=usr/lib/x86_64-linux-gnu  # yabridgectl looks here (and in /usr/lib)
	source_url="https://repo.trisec.no/sources/yabridge/$src.tar.gz"
	maintainer=${DEB_MAINTAINER:-Triangulated <apt@trisec.no>}
	copyright() {  # $1: the package
		cat <<-EOF
			Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
			Upstream-Name: yabridge
			Upstream-Contact: Robbert van der Helm
			Source: https://github.com/robbert-vdh/yabridge
			Comment: $1 built from commit $commit of yabridge's master branch.
			 The complete source (yabridge, its meson subprojects, the Rust crates and the
			 build scripts): $source_url

			Files: *
			Copyright: Robbert van der Helm
			License: GPL-3.0-or-later
			 On Debian and Ubuntu systems, the full text of the GNU General Public License
			 version 3 is in /usr/share/common-licenses/GPL-3. The subprojects and crates keep
			 their own licences, listed in the source tarball.
		EOF
	}
	# $1: the package's staging root. Prints the libraries its programs need, as Depends.
	shlibs() {
		local root=$1 files
		mapfile -t files < <(find "$root/usr" -type f \( -name '*.so' -o -path '*/bin/*' \) ! -name '*.exe.so' ! -name '*.exe')
		mkdir -p /build/shlibs/debian
		printf 'Source: yabridge\n\nPackage: yabridge\nArchitecture: any\n' >/build/shlibs/debian/control
		(cd /build/shlibs && dpkg-shlibdeps -O --ignore-missing-info "${files[@]}" 2>/dev/null) |
			sed -n 's/^shlibs:Depends=//p'
	}
	# $1: package, $2: staging root, $3: Depends, $4: Recommends, $5: description (first line),
	# $6: the rest of the description (lines starting with a space).
	control() {
		local size
		size=$(du -sk --exclude=DEBIAN "$2" | cut -f1)
		mkdir -p "$2/DEBIAN"
		{
			echo "Package: $1"
			echo "Version: $version"
			echo "Architecture: amd64"
			echo "Maintainer: $maintainer"
			echo "Installed-Size: $size"
			echo "Depends: $3"
			[[ -n $4 ]] && echo "Recommends: $4"
			echo "Section: sound"
			echo "Priority: optional"
			echo "Homepage: https://github.com/robbert-vdh/yabridge"
			echo "Description: $5"
			printf '%s\n' "$6"
		} >"$2/DEBIAN/control"
		(cd "$2" && find usr -type f -exec md5sum {} + | sort -k2) >"$2/DEBIAN/md5sums"
		dpkg-deb --root-owner-group -Zxz --build "$2" "/build/out/${1}_${version}_amd64.deb" >/dev/null
	}
	note=" Built from yabridge's master branch (commit ${commit:0:8}), which takes mouse clicks in
 plug-in windows with Wine 9.22 and newer; yabridge 5.1.1 doesn't."

	root=/build/stage/yabridge
	install -Dm755 -t "$root/usr/bin" build/yabridge-host.exe build/yabridge-host.exe.so
	install -Dm755 -t "$root/$libdir" build/libyabridge-{vst2,vst3,clap}.so build/libyabridge-chainloader-{vst2,vst3,clap}.so
	strip --strip-unneeded "$root/usr/bin/yabridge-host.exe.so" "$root/$libdir"/*.so
	install -Dm644 -t "$root/usr/share/doc/yabridge" README.md /build/BUILD-INFO
	gzip -9n <CHANGELOG.md >"$root/usr/share/doc/yabridge/CHANGELOG.md.gz"
	copyright yabridge >"$root/usr/share/doc/yabridge/copyright"
	# The host is a Wine program: Ubuntu's Wine, or WineHQ's packages.
	control yabridge "$root" \
		"$(shlibs "$root"), libxcb1, wine (>= 9.22) | winehq-staging | winehq-devel | winehq-stable" \
		"yabridgectl, libdbus-1-3" \
		"Use Windows VST2, VST3 and CLAP plugins on Linux" \
		" yabridge runs Windows plug-ins in Wine and bridges them to native Linux hosts
 (DAWs, Tormix), with their own windows.
$note"

	root=/build/stage/yabridgectl
	install -Dm755 -t "$root/usr/bin" target/release/yabridgectl
	strip --strip-unneeded "$root/usr/bin/yabridgectl"
	install -Dm644 /build/BUILD-INFO "$root/usr/share/doc/yabridgectl/BUILD-INFO"
	copyright yabridgectl >"$root/usr/share/doc/yabridgectl/copyright"
	control yabridgectl "$root" "$(shlibs "$root")" "yabridge" \
		"Set up and manage yabridge" \
		" yabridgectl finds Windows plug-ins and makes the bridges Linux hosts load
 (yabridgectl add <folder>, then yabridgectl sync).
$note"

	echo "==> Out"
	dest=/out/$version
	rm -rf "$dest"
	mkdir -p "$dest"
	cp /build/out/* "$dest/"
	ln -sfn "$version" /out/latest
	chown -R "${HOST_UID:-0}:${HOST_GID:-0}" "$dest" /out/latest
	ls -l "$dest"
	exit 0
fi

# ---------- on the host ----------
here=$(cd "$(dirname "$0")" && pwd)
# The repository's .env, then this folder's (which wins).
for env in "$here/../../../.env" "$here/.env"; do
	if [[ -f $env ]]; then
		set -a
		# shellcheck source=/dev/null
		. "$env"
		set +a
	fi
done
(($# <= 1)) || die "usage: ./build-deb.sh [commit or tag]"
command -v docker >/dev/null || die "needs docker"
image=${UBUNTU_IMAGE:-ubuntu:26.04}
mkdir -p "$here/out"
echo "==> Building in $image"
docker run --rm \
	-v "$here:/pkg:ro" -v "$here/out:/out" \
	-e YABRIDGE_REF="${1:-master}" -e DEB_REVISION -e DEB_MAINTAINER \
	-e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
	"$image" bash /pkg/build-deb.sh --inside
echo "==> Done: $here/out/$(readlink "$here/out/latest")"
