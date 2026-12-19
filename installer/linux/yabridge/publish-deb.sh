#!/usr/bin/env bash
# Publishes the yabridge packages of the last ./build-deb.sh (or of the folder given) to the
# APT repo at https://repo.trisec.no, over SSH to the server that serves it.
#
#   ./publish-deb.sh                  # out/latest
#   ./publish-deb.sh out/<version>
#
# The repo is reprepro's, inside the updater container of repo.trisec.no's stack
# (infra_config/repo.trisec.no), which also holds the repo's signing key. So this script:
# 1. Asks the repo which yabridge version it has; stops if that is this one or newer.
# 2. Uploads the source tarball to /sources/yabridge/ (served for the GPL; a published one
#    is never replaced or removed), then adds the .debs with reprepro, which signs the repo.
#    The repo keeps one version of each package: the new one replaces the old.
# The updater adds packages from GitHub releases on its own; it leaves these alone.
#
# Settings, in .env here or at the top of the Tormix repository (not in git; copy
# .env.example), or the environment:
#   YABRIDGE_PUBLISH_HOST   SSH login of the repo server (user@host), which may run docker
#   YABRIDGE_REPO_CONTAINER the updater's container (default ironkey-apt-updater)
#   YABRIDGE_SUITE          the APT suite (default stable)
set -euo pipefail
cd "$(dirname "$0")"

die() {
	echo "publish-deb.sh: $*" >&2
	exit 1
}

# The repository's .env, then this folder's (which wins).
for env in ../../../.env .env; do
	if [[ -f $env ]]; then
		set -a
		# shellcheck source=/dev/null
		. "$env"
		set +a
	fi
done
host=${YABRIDGE_PUBLISH_HOST:-}
container=${YABRIDGE_REPO_CONTAINER:-ironkey-apt-updater}
suite=${YABRIDGE_SUITE:-stable}
[[ -n $host ]] || die "set YABRIDGE_PUBLISH_HOST in .env (see .env.example)"
(($# <= 1)) || die "usage: ./publish-deb.sh [out/<version>]"

dir=${1:-out/latest}
[[ -d $dir ]] || die "no $dir: run ./build-deb.sh first"
dir=$(cd "$dir" && pwd -P)
mapfile -t debs < <(cd "$dir" && ls -1 ./*.deb 2>/dev/null | sed 's|^\./||')
mapfile -t sources < <(cd "$dir" && ls -1 ./*-source.tar.gz 2>/dev/null | sed 's|^\./||')
((${#debs[@]})) || die "no .deb in $dir"
((${#sources[@]} == 1)) || die "$dir needs exactly one source tarball"

version=
for d in "${debs[@]}"; do
	v=$(dpkg-deb -f "$dir/$d" Version)
	[[ -z $version || $v == "$version" ]] || die "$dir holds two versions ($version, $v)"
	version=$v
done
echo "==> yabridge $version: ${debs[*]}"

# Every command on the server runs in the updater's container, as root there.
in_repo() {
	ssh "$host" "docker exec -i -e GNUPGHOME=/gnupg $container $*"
}

echo "==> Reading the repo on $host"
published=$(in_repo "reprepro -b /repo --list-format '\${version}\n' list $suite yabridge" | head -1)
if [[ -n $published ]]; then
	echo "    has $published"
	if dpkg --compare-versions "$published" ge "$version"; then
		[[ $published == "$version" ]] && { echo "==> Already published."; exit 0; }
		die "the repo has a newer yabridge ($published); build a newer commit, or raise DEB_REVISION"
	fi
else
	echo "    has no yabridge yet"
fi

echo "==> Uploading the source and adding the packages"
# One tar stream with the files and the script that adds them, unpacked in the container.
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
cp "$dir/${sources[0]}" "${debs[@]/#/$dir/}" "$stage/"
cat >"$stage/add.sh" <<'EOF'
# In the updater's container: $1 the unpacked upload, $2 the suite.
set -e
t=$1 suite=$2 to=/repo/sources/yabridge
mkdir -p "$to"
for s in "$t"/*-source.tar.gz; do
	n=$(basename "$s")
	if [ -e "$to/$n" ]; then
		echo "    source: there already"
	else
		# Under another name first, so the file appears whole.
		cp "$s" "$to/.$n.part" && mv "$to/.$n.part" "$to/$n"
		echo "    source: https://repo.trisec.no/sources/yabridge/$n"
	fi
done
for d in "$t"/*.deb; do
	# --waitforlock: the updater may be using the repo (tried again every 10 s).
	reprepro -b /repo --waitforlock 30 includedeb "$suite" "$d"
done
echo "==> The repo now has:"
reprepro -b /repo list "$suite" yabridge
reprepro -b /repo list "$suite" yabridgectl
EOF
remote='t=$(mktemp -d) && tar -C "$t" -xf - && sh "$t/add.sh" "$t" '"$suite"'; r=$?; rm -rf "$t"; exit $r'
tar -C "$stage" -cf - . | ssh "$host" "docker exec -i -e GNUPGHOME=/gnupg $container sh -c $(printf %q "$remote")"
echo "==> Done. On Ubuntu: sudo apt update && sudo apt install yabridge"
