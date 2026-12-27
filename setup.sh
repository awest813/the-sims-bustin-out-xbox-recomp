#!/usr/bin/env bash
# One-click interactive setup script for Linux & macOS
# The Sims: Bustin' Out (USA) - Native Static Recompilation
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$REPO_ROOT"

ISO_PATH=""
CHECK_ONLY=0
SKIP_LAUNCH=0
FORCE_RECOMP=0
FORCE_BUILD=0
NO_PROMPT=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --iso)          ISO_PATH="${2:-}"; shift 2 ;;
        --check-only)   CHECK_ONLY=1; shift ;;
        --skip-launch)  SKIP_LAUNCH=1; shift ;;
        --force-recomp) FORCE_RECOMP=1; shift ;;
        --force-build)  FORCE_BUILD=1; shift ;;
        --no-prompt)    NO_PROMPT=1; shift ;;
        -h|--help)
            echo "Usage: ./setup.sh [options]"
            echo "  --iso <path>      Path to Original Xbox .iso/.xiso or extracted default.xbe"
            echo "  --check-only      Verify prerequisites and exit"
            echo "  --force-recomp    Re-run static recompilation even if src/recomp/gen exists"
            echo "  --force-build     Force a fresh Release build"
            echo "  --skip-launch     Do not prompt to launch after building"
            echo "  --no-prompt       Non-interactive mode"
            exit 0
            ;;
        *) echo "Unknown option: $1"; exit 1 ;;
    esac
done

OS_NAME="$(uname -s)"
if [[ "$OS_NAME" == "Darwin" ]]; then
    PLATFORM="macOS"
    NPROC="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
else
    PLATFORM="Linux"
    NPROC="$(nproc 2>/dev/null || echo 4)"
fi

echo ""
echo "======================================================================"
echo "  The Sims: Bustin' Out (USA) - Native $PLATFORM Setup Wizard"
echo "======================================================================"
echo ""

ok()   { printf "  [OK]   %s\n" "$1"; }
info() { printf "  [INFO] %s\n" "$1"; }
warn() { printf "  [WARN] %s\n" "$1"; }
err()  { printf "  [ERR]  %s\n" "$1" >&2; }

print_install_hint() {
    echo ""
    if [[ "$PLATFORM" == "macOS" ]]; then
        echo "  Install prerequisites with Homebrew:"
        echo "    brew install cmake pkg-config sdl2 libepoxy python@3.12"
    elif command -v apt-get >/dev/null 2>&1; then
        echo "  Install prerequisites on Debian/Ubuntu:"
        echo "    sudo apt-get update && sudo apt-get install -y build-essential cmake pkg-config libsdl2-dev libepoxy-dev python3 python3-pip"
    elif command -v dnf >/dev/null 2>&1; then
        echo "  Install prerequisites on Fedora:"
        echo "    sudo dnf install -y gcc cmake pkgconf-pkg-config SDL2-devel libepoxy-devel python3 python3-pip"
    elif command -v pacman >/dev/null 2>&1; then
        echo "  Install prerequisites on Arch / SteamOS:"
        echo "    sudo pacman -S --needed base-devel cmake pkgconf sdl2 libepoxy python python-pip"
    else
        echo "  Install: C compiler (gcc/clang), cmake >= 3.20, pkg-config, SDL2, libepoxy, python3 >= 3.10"
    fi
}

# ── Step 1: Check Prerequisites ──────────────────────────────────────────────
echo "[Step 1/4] Checking prerequisites..."
MISSING=()

if command -v python3 >/dev/null 2>&1; then
    PY_VER="$(python3 --version 2>&1)"
    ok "Python found: $PY_VER ($(command -v python3))"
else
    err "python3 (3.10+) not found."
    MISSING+=("python3")
fi

if command -v cmake >/dev/null 2>&1; then
    ok "CMake found: $(cmake --version | head -n1)"
else
    err "cmake (3.20+) not found."
    MISSING+=("cmake")
fi

if command -v cc >/dev/null 2>&1 || command -v gcc >/dev/null 2>&1 || command -v clang >/dev/null 2>&1; then
    CC_BIN="$(command -v cc || command -v clang || command -v gcc)"
    ok "C compiler found: $CC_BIN"
else
    err "C compiler (gcc or clang) not found."
    MISSING+=("C compiler")
fi

if command -v pkg-config >/dev/null 2>&1; then
    if pkg-config --exists sdl2; then
        ok "SDL2 found: $(pkg-config --modversion sdl2)"
    else
        err "SDL2 development package (sdl2) not found via pkg-config."
        MISSING+=("sdl2")
    fi
    if pkg-config --exists epoxy; then
        ok "libepoxy found: $(pkg-config --modversion epoxy)"
    else
        err "libepoxy development package (epoxy) not found via pkg-config."
        MISSING+=("libepoxy")
    fi
else
    err "pkg-config not found."
    MISSING+=("pkg-config")
fi

if command -v python3 >/dev/null 2>&1; then
    if python3 -c "import capstone" 2>/dev/null; then
        ok "Python 'capstone' package is installed."
    elif [[ "$CHECK_ONLY" -eq 1 ]]; then
        warn "Python 'capstone' package not installed yet (setup will install it via pip)."
    else
        info "Installing Python 'capstone' package..."
        python3 -m pip install --quiet capstone || python3 -m pip install --user --break-system-packages --quiet capstone || MISSING+=("capstone")
        if python3 -c "import capstone" 2>/dev/null; then
            ok "Installed Python 'capstone' package."
        fi
    fi
fi

if [[ "${#MISSING[@]}" -gt 0 ]]; then
    err "Missing prerequisite(s): ${MISSING[*]}"
    print_install_hint
    exit 1
fi

if [[ "$CHECK_ONLY" -eq 1 ]]; then
    echo ""
    ok "All prerequisites satisfied! Ready to run ./setup.sh."
    exit 0
fi

# ── Step 2: Game Files / ISO Extraction ──────────────────────────────────────
echo ""
echo "[Step 2/4] Checking game files (game/default.xbe)..."

check_xbe_tid() {
    python3 - "$1" <<'PY'
import struct, sys
b = open(sys.argv[1], "rb").read(8192)
assert len(b) >= 0x120 and b[:4] == b"XBEH"
base = struct.unpack_from("<I", b, 0x104)[0]
cva  = struct.unpack_from("<I", b, 0x118)[0]
off  = cva - base
assert 0 <= off <= len(b) - 12
print(f"0x{struct.unpack_from('<I', b, off + 8)[0]:08X}")
PY
}

find_nearby_xbox_iso() {
    python3 - "$REPO_ROOT" <<'PY'
import os, sys
root = sys.argv[1]
parent = os.path.dirname(root)
dirs = [root]
if parent and os.path.isdir(parent):
    dirs.append(parent)
    for e in sorted(os.listdir(parent)):
        p = os.path.join(parent, e)
        if p != root and os.path.isdir(p):
            dirs.append(p)
MAGIC = b"MICROSOFT*XBOX*MEDIA"
OFFSETS = (0x10000, 0x18310000, 0x0FDA0000, 0x02090000)
def is_xiso(path):
    try:
        sz = os.path.getsize(path)
        with open(path, "rb") as f:
            for off in OFFSETS:
                if off + 20 <= sz:
                    f.seek(off)
                    if f.read(20) == MAGIC:
                        return True
    except OSError:
        pass
    return False
fallback = ""
for d in dirs:
    try:
        entries = sorted(os.listdir(d))
    except OSError:
        continue
    for name in entries:
        low = name.lower()
        if low.endswith(".iso") or low.endswith(".xiso"):
            p = os.path.join(d, name)
            if os.path.isfile(p) and is_xiso(p):
                if "sims" in low or "bustin" in low:
                    print(p); sys.exit(0)
                if not fallback:
                    fallback = p
if fallback:
    print(fallback)
PY
}

pick_file_dialog() {
    if [[ "$PLATFORM" == "macOS" ]] && command -v osascript >/dev/null 2>&1; then
        osascript -e 'POSIX path of (choose file with prompt "Select your Original Xbox ISO (.iso) or extracted default.xbe for The Sims: Bustin'\'' Out:")' 2>/dev/null || true
    elif command -v zenity >/dev/null 2>&1 && [[ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]]; then
        zenity --file-selection --title="Select The Sims: Bustin' Out Xbox ISO or default.xbe" --file-filter="Xbox ISO or default.xbe | *.iso *.xiso default.xbe" 2>/dev/null || true
    elif command -v kdialog >/dev/null 2>&1 && [[ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]]; then
        kdialog --getopenfilename "$HOME" "*.iso *.xiso default.xbe | Xbox ISO or default.xbe" 2>/dev/null || true
    else
        read -r -p "  Enter full path to your Xbox .iso or extracted default.xbe: " ans || true
        echo "${ans//\"/}"
    fi
}

GAME_FILE_COUNT=0
if [[ -d "game" ]]; then
    GAME_FILE_COUNT="$(find game -maxdepth 1 -type f | wc -l | tr -d ' ')"
fi

if [[ -f "game/default.xbe" && "$GAME_FILE_COUNT" -ge 5 ]]; then
    TID="$(check_xbe_tid game/default.xbe 2>/dev/null || echo unknown)"
    ok "Found extracted game files in game/ ($GAME_FILE_COUNT files, Title ID: $TID)"
else
    CHOSEN="$ISO_PATH"
    if [[ -z "$CHOSEN" ]]; then
        DETECTED="$(find_nearby_xbox_iso)"
        if [[ -n "$DETECTED" ]]; then
            info "Detected nearby Xbox ISO: $DETECTED"
            if [[ "$NO_PROMPT" -eq 1 ]]; then
                CHOSEN="$DETECTED"
            else
                read -r -p "  Extract this ISO into game/? (Original ISO is never modified) [Y/n]: " ans || true
                if [[ -z "$ans" || "$ans" =~ ^[Yy] ]]; then
                    CHOSEN="$DETECTED"
                fi
            fi
        fi
    fi
    if [[ -z "$CHOSEN" && "$NO_PROMPT" -eq 0 ]]; then
        CHOSEN="$(pick_file_dialog)"
    fi
    if [[ -z "$CHOSEN" || ! -f "$CHOSEN" ]]; then
        err "No Xbox ISO / default.xbe selected and game/default.xbe not found."
        exit 1
    fi

    if [[ "${CHOSEN,,}" == *.xbe ]]; then
        SRC_DIR="$(cd "$(dirname "$CHOSEN")" && pwd)"
        mkdir -p game
        DST_DIR="$(cd game && pwd)"
        if [[ "$SRC_DIR" != "$DST_DIR" ]]; then
            info "Copying extracted game files from $SRC_DIR -> game/ ..."
            cp -R "$SRC_DIR"/. game/
        fi
    else
        info "Extracting Xbox ISO -> game/ (original ISO is untouched)..."
        mkdir -p game
        PYTHONPATH="$REPO_ROOT/third_party/xboxrecomp" python3 -m tools.xiso unpack "$CHOSEN" -o game
    fi

    if [[ ! -f "game/default.xbe" ]]; then
        err "default.xbe was not found in game/ after extraction."
        exit 1
    fi
    TID="$(check_xbe_tid game/default.xbe 2>/dev/null || echo unknown)"
    GAME_FILE_COUNT="$(find game -maxdepth 1 -type f | wc -l | tr -d ' ')"
    ok "Ready: $GAME_FILE_COUNT files in game/ (Title ID: $TID)"
fi

# ── Step 3: Static Recompilation ─────────────────────────────────────────────
echo ""
echo "[Step 3/4] Static recompilation (x86 -> C)..."
if [[ -f "src/recomp/gen/recomp_dispatch.c" && "$FORCE_RECOMP" -eq 0 ]]; then
    ok "Recompiled C sources already present in src/recomp/gen/ (pass --force-recomp to regenerate)."
else
    export PYTHONPATH="$REPO_ROOT/third_party/xboxrecomp"
    info "[1/4] Disassembling game/default.xbe -> analysis/disasm ..."
    python3 -m tools.disasm game/default.xbe -o analysis/disasm
    info "[2/4] Identifying functions -> analysis/func_id ..."
    python3 -m tools.func_id game/default.xbe \
        --functions analysis/disasm/functions.json \
        --strings analysis/disasm/strings.json \
        --xrefs analysis/disasm/xrefs.json \
        -o analysis/func_id
    info "[3/4] Running ABI analysis -> analysis/abi ..."
    python3 -m tools.abi_analysis game/default.xbe \
        --disasm-dir analysis/disasm \
        --func-id-dir analysis/func_id \
        --output-dir analysis/abi
    info "[4/4] Lifting x86 -> C into src/recomp/gen (excluding manual overrides)..."
    python3 -m tools.recomp game/default.xbe \
        --game-name "The Sims Bustin Out" \
        --all \
        --split 250 \
        --gen-dir src/recomp/gen \
        --disasm-dir analysis/disasm \
        --func-id-dir analysis/func_id \
        --abi-dir analysis/abi \
        --exclude-manual src/recomp_manual.c
    ok "Static recompilation completed."
fi

# ── Step 4: Configure & Build Release Executable ─────────────────────────────
echo ""
echo "[Step 4/4] Building native $PLATFORM executable (Release, $NPROC jobs)..."
EXE_PATH="$REPO_ROOT/build/sims_bustin_out_recomp"
if [[ -x "$EXE_PATH" && "$FORCE_BUILD" -eq 0 && "$FORCE_RECOMP" -eq 0 ]] \
   && [[ "$EXE_PATH" -nt "CMakeLists.txt" ]] \
   && [[ "$EXE_PATH" -nt "src/recomp/gen/recomp_dispatch.c" ]]; then
    ok "Executable is already up-to-date: build/sims_bustin_out_recomp"
else
    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build --parallel "$NPROC"
    ok "Build succeeded: build/sims_bustin_out_recomp"
fi

echo ""
echo "======================================================================"
echo "  Setup Complete! Run ./play.sh anytime to launch the game."
echo "======================================================================"
echo ""

if [[ "$SKIP_LAUNCH" -eq 0 && "$NO_PROMPT" -eq 0 ]]; then
    read -r -p "  Launch The Sims: Bustin' Out now? [Y/n]: " launch || true
    if [[ -z "$launch" || "$launch" =~ ^[Yy] ]]; then
        exec "$REPO_ROOT/play.sh"
    fi
fi
