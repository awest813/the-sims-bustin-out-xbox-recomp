#!/usr/bin/env bash
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$REPO_ROOT"

EXE="$REPO_ROOT/build/sims_bustin_out_recomp"
if [[ ! -x "$EXE" ]]; then
    echo ""
    echo "The Sims: Bustin' Out has not been built yet."
    read -r -p "Run ./setup.sh now to extract your ISO and build automatically? [Y/n]: " ans || true
    if [[ -z "$ans" || "$ans" =~ ^[Yy] ]]; then
        exec "$REPO_ROOT/setup.sh"
    fi
    exit 0
fi

echo "Launching The Sims: Bustin' Out (Native SDL2 Port)..."
exec "$EXE" "$@"
