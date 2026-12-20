#!/usr/bin/env bash
# Shared configuration for every script in this repo.
# Override any value by exporting it before calling a script,
# or in scripts/env.local.sh (gitignored -- copy env.local.sh.example).

# --- debug log -------------------------------------------------------------
# The loader sends UDP log packets here. Set PC_IP to your PC's address.
# 18194, as SF2 and Vector: the only port the Hyper-V firewall rule for
# WSL lets in (2026-12-20). Do not run two projects' log.sh at once.
PC_IP="${PC_IP:-255.255.255.255}"
LOG_PORT="${LOG_PORT:-18194}"

# --- paths -----------------------------------------------------------------
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$REPO_ROOT/build}"
APK_DIR="${APK_DIR:-$REPO_ROOT/apk}"
GAME_OUT="${GAME_OUT:-$REPO_ROOT/game_out}"

# --- toolchain -------------------------------------------------------------
# All compilation runs in Docker. Same Dockerfile as Vector/SF2, so it
# builds from their layer cache.
DOCKER_IMAGE="${DOCKER_IMAGE:-ecds-vitasdk:latest}"

if [ -f "$REPO_ROOT/scripts/env.local.sh" ]; then . "$REPO_ROOT/scripts/env.local.sh"; fi
