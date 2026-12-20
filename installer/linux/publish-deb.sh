#!/usr/bin/env bash
# Adds .deb packages to the APT repo at https://repo.trisec.no, over SSH to the server that
# serves it: Tormix's own builds between releases, and yabridge (yabridge/publish-deb.sh).
#
#   installer/linux/publish-deb.sh                      # Tormix's newest .deb in build-linux/packages
#   installer/linux/publish-deb.sh DEB...               # these
#   installer/linux/publish-deb.sh --source FILE DEB... # and their source, at /sources/<package>/
#
# Releases need none of this: the release workflow (.github/workflows/linux-packages.yml)
# attaches the .deb to the GitHub Release, and the repo's updater adds it from there.
#
# The repo is reprepro's, inside the updater container of repo.trisec.no's stack
# (infra_config/repo.trisec.no), which also holds the repo's signing key. So this script:
# 1. Asks the repo which version of each package it has: one it has already is left out, and
#    it stops if the repo has a newer one.
# 2. Uploads the source (if given; a published one is never replaced or removed), then adds
#    the .debs with reprepro, which signs the repo. The repo keeps one version of each
#    package: the new one replaces the old.
#
# Settings, in .env at the top of the Tormix repository (not in git), or the environment:
#   REPO_PUBLISH_HOST  SSH login of the repo server (user@host), which may run docker
#   REPO_CONTAINER     the updater's container (default ironkey-apt-updater)
#   REPO_SUITE         the APT suite (default stable)
# (YABRIDGE_PUBLISH_HOST, YABRIDGE_REPO_CONTAINER and YABRIDGE_SUITE, their first names, too.)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)

die() {
	echo "publish-deb.sh: $*" >&2
	exit 1
}

if [[ -f $here/../../.env ]]; then
	set -a
	# shellcheck source=/dev/null
	. "$here/../../.env"
	set +a
fi
host=${REPO_PUBLISH_HOST:-${YABRIDGE_PUBLISH_HOST:-}}
container=${REPO_CONTAINER:-${YABRIDGE_REPO_CONTAINER:-ironkey-apt-updater}}
suite=${REPO_SUITE:-${YABRIDGE_SUITE:-stable}}
[[ -n $host ]] || die "set REPO_PUBLISH_HOST (user@host) in the repository's .env"
command -v dpkg-deb >/dev/null && command -v dpkg >/dev/null ||
	die "needs dpkg and dpkg-deb, to read the packages (Ubuntu has them; Arch: pacman -S dpkg)"

source_file=
if [[ ${1:-} == --source ]]; then
	source_file=${2:-}
	[[ -f $source_file ]] || die "no source file '$source_file'"
	shift 2
fi
debs=("$@")
if ((${#debs[@]} == 0)); then
	# Tormix's newest (cpack -G DEB in build-linux).
	newest=
	for d in "$here"/../../build-linux/packages/tormix_*.deb; do
		[[ -f $d ]] || continue
		if [[ -z $newest ]] || dpkg --compare-versions "$(dpkg-deb -f "$d" Version)" gt "$(dpkg-deb -f "$newest" Version)"; then
			newest=$d
		fi
	done
	[[ -n $newest ]] || die "no .deb given, and none in build-linux/packages (cd build-linux && cpack -G DEB)"
	debs=("$newest")
fi

# Every command on the server runs in the updater's container, as root there.
in_repo() {
	ssh "$host" "docker exec -i -e GNUPGHOME=/gnupg $container $*"
}

echo "==> Reading the repo on $host"
add=() packages=()
for d in "${debs[@]}"; do
	[[ -f $d ]] || die "no file '$d'"
	package=$(dpkg-deb -f "$d" Package)
	version=$(dpkg-deb -f "$d" Version)
	packages+=("$package")
	# Nothing listed: the repo hasn't got it. A failed ssh or docker exec stops here, saying why.
	listed=$(in_repo "reprepro -b /repo --list-format '\${version}\n' list $suite $package") ||
		die "couldn't ask the repo on $host for $package (ssh, or the container $container)"
	published=${listed%%$'\n'*}
	if [[ -z $published ]] || dpkg --compare-versions "$published" lt "$version"; then
		echo "    $package: ${published:-none} -> $version"
		add+=("$d")
	elif [[ $published == "$version" ]]; then
		echo "    $package: $version there already"
	else
		die "the repo has a newer $package ($published than $version)"
	fi
done
if ((${#add[@]} == 0)); then
	echo "==> Already published."
	exit 0
fi

echo "==> Uploading and adding"
# One tar stream with the files and the script that adds them, unpacked in the container.
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
mkdir "$stage/debs"
cp "${add[@]}" "$stage/debs/"
if [[ -n $source_file ]]; then
	cp "$source_file" "$stage/"
fi
cat >"$stage/add.sh" <<'EOF'
# In the updater's container: $1 the unpacked upload, $2 the suite, $3 the source's folder
# (sources/<it>/), then the packages to list.
set -e
t=$1 suite=$2 dir=$3
shift 3
for s in "$t"/*; do
	[ -f "$s" ] && [ "$(basename "$s")" != add.sh ] || continue
	n=$(basename "$s") to=/repo/sources/$dir
	mkdir -p "$to"
	if [ -e "$to/$n" ]; then
		echo "    source: there already"
	else
		# Under another name first, so the file appears whole.
		cp "$s" "$to/.$n.part" && mv "$to/.$n.part" "$to/$n"
		echo "    source: https://repo.trisec.no/sources/$dir/$n"
	fi
done
for d in "$t"/debs/*.deb; do
	# --waitforlock: the updater may be using the repo (tried again every 10 s).
	reprepro -b /repo --waitforlock 30 includedeb "$suite" "$d"
done
echo "==> The repo now has:"
for p in "$@"; do
	reprepro -b /repo list "$suite" "$p"
done
EOF
remote='t=$(mktemp -d) && tar -C "$t" -xf - && sh "$t/add.sh" "$t" "$@"; r=$?; rm -rf "$t"; exit $r'
args=$(printf ' %q' "$suite" "${packages[0]}" "${packages[@]}")
tar -C "$stage" -cf - . | ssh "$host" "docker exec -i -e GNUPGHOME=/gnupg $container sh -c $(printf %q "$remote") sh$args"
echo "==> Done. On Ubuntu: sudo apt update && sudo apt install ${packages[0]}"
