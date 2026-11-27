#!/usr/bin/env bash
# Launch IDAC with an on-demand FFB helper.
#
# Use as a Steam Launch Option:
#   /home/trillian/Projects/IDAC Fix/dist/idac-ffb-launch.sh %command%
#
# The helper is started only for this game run and stopped when the game exits.
# Disable the persistent user service first if you use this wrapper:
#   systemctl --user disable --now idac-ffb-bridge
set -euo pipefail

here="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
helper="${here}/idac-ffb-bridge"
if [[ ! -x "${helper}" ]]; then
    helper="${HOME}/.local/bin/idac-ffb-bridge"
fi
log="${HOME}/idac-ffb-helper.log"

if [[ ! -x "${helper}" ]]; then
    echo "idac-ffb-launch: ${helper} not found; run dist/install.sh first" >&2
    exit 1
fi

"${helper}" --wait --port 45123 >"${log}" 2>&1 &
helper_pid=$!

cleanup() {
    kill "${helper_pid}" 2>/dev/null || true
    wait "${helper_pid}" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

echo "idac-ffb-launch: helper pid ${helper_pid}, log ${log}" >&2

# Run the Proton/game command passed by Steam.
"$@"
