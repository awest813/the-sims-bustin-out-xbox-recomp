#!/usr/bin/env bash
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$REPO_ROOT"

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    echo "The Sims: Bustin' Out (USA) - Native Linux / macOS Launcher"
    echo ""
    echo "Usage: ./play.sh [options]"
    echo ""
    echo "Common options:"
    echo "  --resolution <WxH>             Set window size (e.g. 1280x960, 1280x800, 1920x1080)"
    echo "  --fullscreen / --windowed      Start in borderless fullscreen or windowed mode"
    echo "  --stretch                      Stretch image to fill window (default: 4:3)"
    echo "  --vsync / --no-vsync           Enable or disable VSync"
    echo "  --60fps / --30fps              Unlock 60 FPS or lock to 30 FPS"
    echo "  --mute                         Mute audio output (keeps APU handshake active)"
    echo "  --no-keyboard                  Disable keyboard-to-pad forwarding (gamepad only)"
    echo "  --fps                          Show live FPS counter in title bar (F2 toggles)"
    echo "  --launcher                     Print active sims_launcher.ini settings and exit"
    echo "  --write-config                 Save current CLI flags to sims_launcher.ini"
    echo "  --config <path.ini>            Use a custom INI file"
    echo "  --inspect-iso <file.iso>       Inspect an Original Xbox ISO"
    echo "  --extract-iso <iso> <dir>      Extract an Original Xbox ISO"
    echo ""
    echo "In-game hotkeys:"
    echo "  F11 or Alt+Enter               Toggle borderless fullscreen (Ctrl+Cmd+F on macOS)"
    echo "  F2                             Toggle live FPS counter in window title"
    exit 0
fi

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
