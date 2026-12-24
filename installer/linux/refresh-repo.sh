#!/usr/bin/env bash
# Makes https://repo.trisec.no pick up the latest releases now: restarts its updater container,
# which reads them from GitHub as it starts (and otherwise every 6 hours).
#
#   installer/linux/refresh-repo.sh
#
# Run it once the release has its packages (the Packages workflow is done). It waits for an update
# already going, so the repo isn't left half written, then shows what the new one did.
#
# Settings, in .env at the top of the Tormix repository (not in git), or the environment:
#   REPO_PUBLISH_HOST  SSH login of the repo server (user@host), which may run docker
#   REPO_CONTAINER     the updater's container (default ironkey-apt-updater)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)

die() {
	echo "refresh-repo.sh: $*" >&2
	exit 1
}

if [[ -f $here/../../.env ]]; then
	set -a
	# shellcheck source=/dev/null
	. "$here/../../.env"
	set +a
fi
host=${REPO_PUBLISH_HOST:-}
container=${REPO_CONTAINER:-ironkey-apt-updater}
[[ -n $host ]] || die "set REPO_PUBLISH_HOST (user@host) in the repository's .env"

ssh -o ConnectTimeout=15 "$host" "bash -s -- $(printf %q "$container")" <<'REMOTE' || die "the repo wasn't refreshed"
set -euo pipefail
container=$1

# Between updates the updater only sleeps. Up to 5 minutes.
wait_idle() {
	local processes
	for ((i = 0; i < 150; i++)); do
		processes=$(docker top "$container" -eo pid,args)
		if grep -qE ' sleep [0-9]+$' <<<"$processes"; then return 0; fi
		sleep 2
	done
	return 1
}

if [[ $(docker inspect -f '{{.State.Running}}' "$container") == true ]]; then
	wait_idle || { echo "$container is still updating after 5 minutes: not restarted" >&2; exit 1; }
fi
echo "==> Restarting $container"
docker restart -t 2 "$container" >/dev/null
started=$(docker inspect -f '{{.State.StartedAt}}' "$container")
finished=yes
wait_idle || finished=
docker logs --since "$started" "$container" 2>&1
[[ -n $finished ]] || { echo "$container isn't done after 5 minutes" >&2; exit 1; }
REMOTE
echo "==> Done."
