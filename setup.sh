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
INSTALL_DESKTOP=0
INSTALL_APP=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --iso)             ISO_PATH="${2:-}"; shift 2 ;;
        --check-only)      CHECK_ONLY=1; shift ;;
        --skip-launch)     SKIP_LAUNCH=1; shift ;;
        --force-recomp)    FORCE_RECOMP=1; shift ;;
        --force-build)     FORCE_BUILD=1; shift ;;
        --no-prompt)       NO_PROMPT=1; shift ;;
        --install-desktop) INSTALL_DESKTOP=1; shift ;;
        --install-app)     INSTALL_APP=1; shift ;;
        -h|--help)
            echo "Usage: ./setup.sh [options]"
            echo "  --iso <path>       Path to Original Xbox .iso/.xiso or extracted default.xbe"
            echo "  --check-only       Verify prerequisites and exit"
            echo "  --force-recomp     Re-run static recompilation even if src/recomp/gen exists"
            echo "  --force-build      Force a fresh Release build"
            echo "  --install-desktop  Install a Linux application menu entry + Plumbob icon (~/.local/share)"
            echo "  --install-app      Create a double-clickable macOS 'The Sims Bustin' Out.app' bundle"
            echo "  --skip-launch      Do not prompt to launch after building"
            echo "  --no-prompt        Non-interactive mode"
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

to_lower() {
    printf '%s' "$1" | tr '[:upper:]' '[:lower:]'
}

find_game_xbe() {
    if [[ -f "game/default.xbe" ]]; then
        echo "game/default.xbe"
        return 0
    fi
    if [[ -d "game" ]]; then
        find game -maxdepth 1 -type f -iname "default.xbe" 2>/dev/null | head -n 1 || true
    fi
}

install_linux_desktop_entry() {
    local app_dir="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
    local icon_dir="${XDG_DATA_HOME:-$HOME/.local/share}/icons/hicolor/scalable/apps"
    local desktop_file="$app_dir/sims-bustin-out-recomp.desktop"
    local icon_file="$icon_dir/sims-bustin-out-recomp.svg"

    mkdir -p "$app_dir" "$icon_dir"
    cat > "$icon_file" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <polygon points="32,4 16,32 32,32" fill="#8cff98"/>
  <polygon points="32,4 48,32 32,32" fill="#38e058"/>
  <polygon points="32,60 16,32 32,32" fill="#22bc40"/>
  <polygon points="32,60 48,32 32,32" fill="#12842e"/>
  <polygon points="32,4 48,32 32,60 16,32" fill="none" stroke="#0c5c24" stroke-width="2"/>
</svg>
SVG
    cat > "$desktop_file" <<EOF
[Desktop Entry]
Type=Application
Name=The Sims: Bustin' Out (Native Port)
Comment=Native static recompilation of The Sims: Bustin' Out (Original Xbox)
Exec=$REPO_ROOT/play.sh
Path=$REPO_ROOT
Icon=sims-bustin-out-recomp
Terminal=false
Categories=Game;Simulation;
EOF
    chmod +x "$desktop_file"
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "$app_dir" >/dev/null 2>&1 || true
    fi
    ok "Installed Linux desktop shortcut: $desktop_file"
}

install_macos_app_bundle() {
    local app_dir="$REPO_ROOT/The Sims Bustin' Out.app"
    local icon_key=""
    mkdir -p "$app_dir/Contents/MacOS" "$app_dir/Contents/Resources"
    if [[ -f "$REPO_ROOT/assets/plumbob.ico" ]] && command -v sips >/dev/null 2>&1; then
        if sips -s format icns "$REPO_ROOT/assets/plumbob.ico" --out "$app_dir/Contents/Resources/AppIcon.icns" >/dev/null 2>&1; then
            icon_key="    <key>CFBundleIconFile</key>
    <string>AppIcon</string>"
        fi
    fi
    cat > "$app_dir/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleName</key>
    <string>The Sims: Bustin' Out</string>
    <key>CFBundleDisplayName</key>
    <string>The Sims: Bustin' Out</string>
    <key>CFBundleIdentifier</key>
    <string>com.xboxrecomp.the-sims-bustin-out</string>
    <key>CFBundleVersion</key>
    <string>1.0.0</string>
    <key>CFBundleShortVersionString</key>
    <string>1.0.0</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleExecutable</key>
    <string>sims-launcher</string>
${icon_key}
    <key>NSHighResolutionCapable</key>
    <true/>
</dict>
</plist>
PLIST
    cat > "$app_dir/Contents/MacOS/sims-launcher" <<EOF
#!/usr/bin/env bash
exec "$REPO_ROOT/play.sh" "\$@"
EOF
    chmod +x "$app_dir/Contents/MacOS/sims-launcher"
    ok "Created macOS app bundle: $app_dir"
}

print_install_hint() {
    echo ""
    if [[ "$PLATFORM" == "macOS" ]]; then
        echo "  Install prerequisites with Homebrew:"
        echo "    brew install cmake ninja pkg-config sdl2 libepoxy openssl@3 python@3.12"
    elif command -v apt-get >/dev/null 2>&1; then
        echo "  Install prerequisites on Debian / Ubuntu / Mint:"
        echo "    sudo apt-get update && sudo apt-get install -y build-essential cmake ninja-build pkg-config libsdl2-dev libepoxy-dev libssl-dev python3 python3-venv python3-pip"
    elif command -v dnf >/dev/null 2>&1; then
        echo "  Install prerequisites on Fedora / Nobara:"
        echo "    sudo dnf install -y gcc cmake ninja-build pkgconf-pkg-config SDL2-devel libepoxy-devel openssl-devel python3 python3-pip"
    elif command -v pacman >/dev/null 2>&1; then
        echo "  Install prerequisites on Arch / SteamOS:"
        echo "    sudo pacman -S --needed base-devel cmake ninja pkgconf sdl2 libepoxy openssl python python-pip"
    elif command -v zypper >/dev/null 2>&1; then
        echo "  Install prerequisites on openSUSE:"
        echo "    sudo zypper install -y gcc cmake ninja pkg-config libSDL2-devel libepoxy-devel libopenssl-devel python3 python3-pip"
    else
        echo "  Install: C compiler (gcc/clang), cmake >= 3.20, pkg-config, SDL2, libepoxy, OpenSSL (libcrypto), python3 >= 3.10"
    fi
}

# ── Step 1: Check Prerequisites ──────────────────────────────────────────────
echo "[Step 1/4] Checking prerequisites..."
MISSING=()
PY_BIN="python3"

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
    CC_BIN="$(command -v cc || command -v gcc || command -v clang)"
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
    OPENSSL_HINT_DIR=""
    if pkg-config --exists libcrypto; then
        ok "OpenSSL found: $(pkg-config --modversion libcrypto)"
    elif [[ "$PLATFORM" == "macOS" ]] && command -v brew >/dev/null 2>&1 && [[ -d "$(brew --prefix openssl@3 2>/dev/null || true)" ]]; then
        OPENSSL_HINT_DIR="$(brew --prefix openssl@3)"
        ok "OpenSSL found via Homebrew: $OPENSSL_HINT_DIR"
    elif [[ "$PLATFORM" == "macOS" ]] && [[ -d "/opt/homebrew/opt/openssl@3" ]]; then
        OPENSSL_HINT_DIR="/opt/homebrew/opt/openssl@3"
        ok "OpenSSL found: $OPENSSL_HINT_DIR"
    elif [[ "$PLATFORM" == "macOS" ]] && [[ -d "/usr/local/opt/openssl@3" ]]; then
        OPENSSL_HINT_DIR="/usr/local/opt/openssl@3"
        ok "OpenSSL found: $OPENSSL_HINT_DIR"
    else
        err "OpenSSL development headers (libcrypto / libssl-dev) not found."
        MISSING+=("openssl")
    fi
else
    err "pkg-config not found."
    MISSING+=("pkg-config")
fi

if command -v ninja >/dev/null 2>&1; then
    ok "Ninja found: $(ninja --version) (fast parallel builds enabled)"
fi
if command -v ccache >/dev/null 2>&1; then
    ok "ccache found (compiler caching enabled)"
fi

if command -v python3 >/dev/null 2>&1; then
    if [[ -x "$REPO_ROOT/.venv/bin/python3" ]] && "$REPO_ROOT/.venv/bin/python3" -c "import capstone" 2>/dev/null; then
        PY_BIN="$REPO_ROOT/.venv/bin/python3"
        ok "Python 'capstone' package is installed (in .venv)."
    elif python3 -c "import capstone" 2>/dev/null; then
        ok "Python 'capstone' package is installed."
    elif [[ "$CHECK_ONLY" -eq 1 ]]; then
        warn "Python 'capstone' package not installed yet (setup will install it into .venv or user site-packages)."
    else
        info "Installing Python 'capstone' package..."
        # Prefer an isolated .venv first (clean on Debian 12 / Ubuntu 24.04 / Arch PEP 668).
        if python3 -m venv "$REPO_ROOT/.venv" 2>/dev/null && "$REPO_ROOT/.venv/bin/pip" install --quiet capstone 2>/dev/null; then
            PY_BIN="$REPO_ROOT/.venv/bin/python3"
            ok "Installed Python 'capstone' in local .venv."
        elif python3 -m pip install --user --quiet capstone 2>/dev/null \
          || python3 -m pip install --user --break-system-packages --quiet capstone 2>/dev/null; then
            ok "Installed Python 'capstone' package."
        else
            err "Could not install Python 'capstone' package."
            MISSING+=("capstone")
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
    "$PY_BIN" - "$1" <<'PY'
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
    "$PY_BIN" - "$REPO_ROOT" <<'PY'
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
        zenity --file-selection --title="Select The Sims: Bustin' Out Xbox ISO or default.xbe" --file-filter="Xbox ISO or default.xbe | *.iso *.xiso default.xbe Default.xbe DEFAULT.XBE" 2>/dev/null || true
    elif command -v kdialog >/dev/null 2>&1 && [[ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]]; then
        kdialog --getopenfilename "$HOME" "*.iso *.xiso default.xbe Default.xbe | Xbox ISO or default.xbe" 2>/dev/null || true
    else
        read -r -p "  Enter full path to your Xbox .iso or extracted default.xbe: " ans || true
        echo "${ans//\"/}"
    fi
}

GAME_FILE_COUNT=0
if [[ -d "game" ]]; then
    GAME_FILE_COUNT="$(find game -maxdepth 1 -type f | wc -l | tr -d ' ')"
fi
GAME_XBE="$(find_game_xbe)"

if [[ -n "$GAME_XBE" && -f "$GAME_XBE" && "$GAME_FILE_COUNT" -ge 5 ]]; then
    TID="$(check_xbe_tid "$GAME_XBE" 2>/dev/null || echo unknown)"
    ok "Found extracted game files in game/ ($GAME_FILE_COUNT files, XBE: $GAME_XBE, Title ID: $TID)"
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

    CHOSEN_LOWER="$(to_lower "$CHOSEN")"
    if [[ "$CHOSEN_LOWER" == *.xbe ]]; then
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
        PYTHONPATH="$REPO_ROOT/third_party/xboxrecomp" "$PY_BIN" -m tools.xiso unpack "$CHOSEN" -o game
    fi

    GAME_XBE="$(find_game_xbe)"
    if [[ -z "$GAME_XBE" || ! -f "$GAME_XBE" ]]; then
        err "default.xbe was not found in game/ after extraction."
        exit 1
    fi
    TID="$(check_xbe_tid "$GAME_XBE" 2>/dev/null || echo unknown)"
    GAME_FILE_COUNT="$(find game -maxdepth 1 -type f | wc -l | tr -d ' ')"
    ok "Ready: $GAME_FILE_COUNT files in game/ (XBE: $GAME_XBE, Title ID: $TID)"
fi

# ── Step 3: Static Recompilation ─────────────────────────────────────────────
echo ""
echo "[Step 3/4] Static recompilation (x86 -> C)..."
if [[ -f "src/recomp/gen/recomp_dispatch.c" && "$FORCE_RECOMP" -eq 0 ]]; then
    ok "Recompiled C sources already present in src/recomp/gen/ (pass --force-recomp to regenerate)."
else
    export PYTHONPATH="$REPO_ROOT/third_party/xboxrecomp"
    info "[1/4] Disassembling $GAME_XBE -> analysis/disasm ..."
    "$PY_BIN" -m tools.disasm "$GAME_XBE" -o analysis/disasm
    info "[2/4] Identifying functions -> analysis/func_id ..."
    "$PY_BIN" -m tools.func_id "$GAME_XBE" \
        --functions analysis/disasm/functions.json \
        --strings analysis/disasm/strings.json \
        --xrefs analysis/disasm/xrefs.json \
        -o analysis/func_id
    info "[3/4] Running ABI analysis -> analysis/abi ..."
    "$PY_BIN" -m tools.abi_analysis "$GAME_XBE" \
        --disasm-dir analysis/disasm \
        --func-id-dir analysis/func_id \
        --output-dir analysis/abi
    info "[4/4] Lifting x86 -> C into src/recomp/gen (excluding manual overrides)..."
    "$PY_BIN" -m tools.recomp "$GAME_XBE" \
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
NEEDS_BUILD=0
if [[ ! -x "$EXE_PATH" || "$FORCE_BUILD" -eq 1 || "$FORCE_RECOMP" -eq 1 ]]; then
    NEEDS_BUILD=1
elif [[ "CMakeLists.txt" -nt "$EXE_PATH" || "src/recomp/gen/recomp_dispatch.c" -nt "$EXE_PATH" ]]; then
    NEEDS_BUILD=1
elif [[ -n "$(find src third_party/xboxrecomp/src -maxdepth 3 -type f \( -name '*.c' -o -name '*.h' \) -newer "$EXE_PATH" 2>/dev/null | head -n 1)" ]]; then
    NEEDS_BUILD=1
fi

if [[ "$NEEDS_BUILD" -eq 0 ]]; then
    ok "Executable is already up-to-date: build/sims_bustin_out_recomp"
else
    CMAKE_ARGS=(-S . -B build -DCMAKE_BUILD_TYPE=Release)
    if command -v ninja >/dev/null 2>&1; then
        # Only switch to Ninja if build/ isn't already configured with Makefiles
        if [[ ! -f "build/CMakeCache.txt" ]] || grep -q "CMAKE_GENERATOR:INTERNAL=Ninja" "build/CMakeCache.txt" 2>/dev/null; then
            CMAKE_ARGS+=(-G Ninja)
        fi
    fi
    if command -v ccache >/dev/null 2>&1; then
        CMAKE_ARGS+=(-DCMAKE_C_COMPILER_LAUNCHER=ccache)
    fi
    if [[ -n "${OPENSSL_HINT_DIR:-}" ]]; then
        CMAKE_ARGS+=("-DOPENSSL_ROOT_DIR=$OPENSSL_HINT_DIR")
    fi
    cmake "${CMAKE_ARGS[@]}"
    cmake --build build --parallel "$NPROC"
    ok "Build succeeded: build/sims_bustin_out_recomp"
fi

if [[ "$PLATFORM" == "Linux" && "$INSTALL_DESKTOP" -eq 1 ]]; then
    install_linux_desktop_entry
elif [[ "$PLATFORM" == "macOS" && "$INSTALL_APP" -eq 1 ]]; then
    install_macos_app_bundle
fi

echo ""
echo "======================================================================"
echo "  Setup Complete! Run ./play.sh anytime to launch the game."
if [[ "$PLATFORM" == "Linux" && "$INSTALL_DESKTOP" -eq 0 ]]; then
    echo "  Tip: Run ./setup.sh --install-desktop to add an app menu icon."
elif [[ "$PLATFORM" == "macOS" && "$INSTALL_APP" -eq 0 ]]; then
    echo "  Tip: Run ./setup.sh --install-app to create a Finder .app bundle."
fi
echo "======================================================================"
echo ""

if [[ "$SKIP_LAUNCH" -eq 0 && "$NO_PROMPT" -eq 0 ]]; then
    read -r -p "  Launch The Sims: Bustin' Out now? [Y/n]: " launch || true
    if [[ -z "$launch" || "$launch" =~ ^[Yy] ]]; then
        exec "$REPO_ROOT/play.sh"
    fi
fi
