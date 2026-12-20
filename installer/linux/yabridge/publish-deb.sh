#!/usr/bin/env bash
# Publishes the yabridge packages of the last ./build-deb.sh (or of the folder given) to the
# APT repo at https://repo.trisec.no, with their source at /sources/yabridge/ (for the GPL),
# through ../publish-deb.sh, which says how and which settings it needs (.env).
#
#   ./publish-deb.sh                  # out/latest
#   ./publish-deb.sh out/<version>
set -euo pipefail
cd "$(dirname "$0")"

die() {
	echo "publish-deb.sh: $*" >&2
	exit 1
}

(($# <= 1)) || die "usage: ./publish-deb.sh [out/<version>]"
dir=${1:-out/latest}
[[ -d $dir ]] || die "no $dir: run ./build-deb.sh first"
dir=$(cd "$dir" && pwd -P)
mapfile -t debs < <(ls -1 "$dir"/*.deb 2>/dev/null)
mapfile -t sources < <(ls -1 "$dir"/*-source.tar.gz 2>/dev/null)
((${#debs[@]})) || die "no .deb in $dir"
((${#sources[@]} == 1)) || die "$dir needs exactly one source tarball"

# yabridge first: it names the source's folder and the line on installing.
mapfile -t debs < <(printf '%s\n' "${debs[@]}" | LC_ALL=C sort)
exec ../publish-deb.sh --source "${sources[0]}" "${debs[@]}"
