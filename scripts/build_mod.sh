#!/usr/bin/env bash
# Compile mod/*.cs to mod/ecds_mod.dll, which the eboot embeds. Only
# needed after changing it: the DLL is committed, because compiling needs the
# game's own assemblies (apk/) to refer to and a C# compiler (Docker).
#   ./scripts/build_mod.sh
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
M=apk/assets/bin/Data/Managed
docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -e DOTNET_CLI_TELEMETRY_OPTOUT=1 -v "$PWD:/src" -w /src \
  mcr.microsoft.com/dotnet/sdk:8.0 sh -c "
    dotnet /usr/share/dotnet/sdk/*/Roslyn/bincore/csc.dll -nologo -noconfig -nostdlib -target:library \
      -langversion:5 -optimize+ -debug- -deterministic -warnaserror- \
      -r:$M/mscorlib.dll -r:$M/System.dll -r:$M/System.Core.dll -r:$M/UnityEngine.dll \
      -r:$M/Assembly-CSharp.dll -r:$M/Assembly-CSharp-firstpass.dll \
      -resource:mod/atlas.png,atlas.png -resource:mod/notice.png,notice.png -out:mod/ecds_mod.dll mod/EcdsMod.cs mod/Traffic.cs mod/Repair.cs mod/Look.cs mod/Hud.cs"
ls -l mod/ecds_mod.dll
