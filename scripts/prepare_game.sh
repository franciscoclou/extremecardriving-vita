#!/usr/bin/env bash
# apk/ -> game_out/: the three Unity libraries and the game's data tree,
# laid out as ux0:data/ecds/ expects. Wraps make_game_data.py, the
# standalone tool players will run on their own APK.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"
exec python3 -I "$REPO_ROOT/scripts/make_game_data.py" "$APK_DIR" "$GAME_OUT" "$@"
