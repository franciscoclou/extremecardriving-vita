#!/usr/bin/env bash
# Build the public release and gather what gets published in release/<version>/.
#
#   ./scripts/package_release.sh v1.0
#
# The ELF goes in release/<version>-symbols/, not for publishing: it is what
# reads crash dumps from this exact build.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"

VERSION="${1:?usage: $0 <version, e.g. v1.0>}"
OUT="$REPO_ROOT/release/$VERSION"
"$REPO_ROOT/scripts/build.sh" release clean >/dev/null
BUILD_DIR="$REPO_ROOT/build-release"

mkdir -p "$OUT" "$OUT-symbols"
cp "$BUILD_DIR/ECDS.vpk" "$REPO_ROOT/scripts/make_game_data.py" "$OUT/"
cp "$BUILD_DIR/ecds" "$OUT-symbols/"

# One download for anyone not using GitHub.
cat > "$OUT/INSTALL.txt" <<TXT
Extreme Car Driving Simulator for PS Vita $VERSION

This contains no game files. You need your own APK of Extreme Car Driving
Simulator 4.17.6 (com.aim.racing, versionCode 20070, armeabi-v7a).

By franciscoclou: https://github.com/franciscoclou

1. Vita setup, once: put kubridge.skprx (v0.3.1 or newer) in ur0:tai/, add
   it under *KERNEL in ur0:tai/config.txt (or ux0:tai/config.txt if you have
   one) and reboot. Then run ShaRKBR33D to extract libshacccg.suprx.
2. Install ECDS.vpk with VitaShell. You need about 200 MB free on ux0:.
3. Install Python 3 on your PC and run:
       python make_game_data.py path/to/your.apk ecds
4. Copy the ecds folder it makes to ux0:data/ on the Vita.
5. Start the game. The first start takes two to three minutes on the LOADING
   screen, because the shaders are compiled then. Later starts take about
   15 seconds.

If it doesn't work, the log is ux0:data/ecds/debug.log. Copy it before you
start the game again.
TXT
(cd "$OUT" && python3 -I -c "
import zipfile
z = zipfile.ZipFile('ECDS-Vita-$VERSION.zip', 'w', zipfile.ZIP_DEFLATED)
for f in ('ECDS.vpk', 'make_game_data.py', 'INSTALL.txt'):
    z.write(f)
z.close()")
(cd "$OUT" && sha256sum ECDS.vpk make_game_data.py "ECDS-Vita-$VERSION.zip" > SHA256SUMS.txt && cat SHA256SUMS.txt)
echo ">> release/$VERSION/ is ready to publish"
