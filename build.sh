#!/usr/bin/env bash
set -euo pipefail

# --- Defaults ---
BUILD_TYPE=Release
BUILD_DIR=build
JOBS=${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}
BACKEND=auto
DEPS=false
CLEAN=false
RUN=false
CHECK_UPDATES=true

# --- Helpers ---
info()  { echo "==> $*"; }
warn()  { echo "WARN: $*" >&2; }
die()   { echo "ERR: $*" >&2; exit 1; }

usage() {
    cat <<'EOF'
Usage: ./build.sh [OPTIONS]
  --deps          Install system dependencies
  --clean         Remove build dir before configure
  --backend TYPE  X11 | Wayland | auto  (Linux only, default: auto)
  --type TYPE     Release | Debug | DebugRelease (default: Release)
  --run           Run binary after successful build
  --nocheck       Don't check for updates
  -j N            Parallel jobs
  -h              Show this help
EOF
}

# --- OS detection ---
OS=$(uname -s)
case "$OS" in
    Linux*)  OS=linux ;;
    Darwin*) OS=macos ;;
    MINGW*|MSYS*|CYGWIN*) OS=windows ;;
    *)       die "unsupported OS: $OS" ;;
esac

# --- Linux display server auto-detect ---
if [[ "$OS" == "linux" && "$BACKEND" == "auto" ]]; then
    if [[ "${XDG_SESSION_TYPE:-}" == "wayland" || -n "${WAYLAND_DISPLAY:-}" ]]; then
        BACKEND=Wayland
    else
        BACKEND=X11
    fi
fi

# --- Parse args ---
while [[ $# -gt 0 ]]; do
    case "$1" in
        --deps)     DEPS=true ;;
        --clean)    CLEAN=true ;;
        --backend)  BACKEND="$2"; shift ;;
        --type)     BUILD_TYPE="$2"; shift ;;
        --run)      RUN=true ;;
        --nocheck)  CHECK_UPDATES=false ;;
        -j)         JOBS="$2"; shift ;;
        -h|--help)  usage; exit 0 ;;
        *)          die "unknown option: $1" ;;
    esac
    shift
done

# --- Dependency install (selective per backend) ---
install_deps() {
    info "Installing dependencies..."
    case "$OS" in
        linux)
            [[ -f /etc/os-release ]] || die "cannot detect distro"
            source /etc/os-release
            DISTRO=${ID:-${ID_LIKE%% *}}

            # Base packages needed regardless of display server
            case "$DISTRO" in
                arch|manjaro)
                    BASE="cmake git base-devel openmp ninja pkgconf vulkan-tools vulkan-headers glslang vulkan-intel vulkan-radeon gtk3 libxkbcommon"
                    [[ "$BACKEND" == "X11" ]] && EXTRA="libxrandr libxinerama libxcursor libxi" \
                                                || EXTRA="wayland wayland-protocols"
                    sudo pacman -Syu --needed --noconfirm $BASE $EXTRA
                    ;;
                debian|ubuntu|mint|pop)
                    BASE="cmake git build-essential libomp-dev ninja-build pkg-config libvulkan-dev glslang-tools mesa-vulkan-drivers libgtk-3-dev libxkbcommon-dev"
                    [[ "$BACKEND" == "X11" ]] && EXTRA="libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev" \
                                                || EXTRA="libwayland-dev wayland-protocols"
                    sudo apt-get update && sudo apt-get install -y $BASE $EXTRA
                    ;;
                fedora|rhel|centos)
                    BASE="cmake git gcc-c++ libomp-devel ninja-build pkgconf-pkg-config vulkan-loader-devel vulkan-tools glslang mesa-vulkan-drivers gtk3-devel libxkbcommon-devel"
                    [[ "$BACKEND" == "X11" ]] && EXTRA="libXrandr-devel libXinerama-devel libXcursor-devel libXi-devel" \
                                                || EXTRA="wayland-devel wayland-protocols-devel"
                    sudo dnf install -y $BASE $EXTRA
                    ;;
                *) die "unsupported distro: $DISTRO" ;;
            esac
            ;;

        macos)
            command -v brew >/dev/null || die "Homebrew required"
            brew install cmake git ninja
            warn "Install the LunarG Vulkan SDK manually: https://vulkan.lunarg.com/sdk/home"
            warn "MoltenVK + glslangValidator must be on your PATH before building."
            ;;

        windows)
            die "Use MSYS2 UCRT64 shell. See README.md"
            ;;
    esac
}

check_upstream() {
    echo "Checking for newer code versions..."
    git fetch --quiet origin 2>/dev/null || true

    local behind
    behind=$(git rev-list --count HEAD..origin/HEAD 2>/dev/null || echo 0)
    if [[ "$behind" -gt 0 ]]; then
        echo "INFO: $behind new commit(s) on origin. Run 'git pull' to update."
    fi
}

[[ "$CHECK_UPDATES" == true ]] && check_upstream

[[ "$DEPS" == true ]] && install_deps

# --- Configure & build ---
[[ "$CLEAN" == true && -d "$BUILD_DIR" ]] && rm -rf "$BUILD_DIR"

CMAKE_ARGS=(-S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE="$BUILD_TYPE")
command -v ninja >/dev/null && CMAKE_ARGS+=(-G Ninja)
[[ "$OS" == "linux" ]] && CMAKE_ARGS+=(-DDAGREADER_BACKEND="$BACKEND")

info "cmake ${CMAKE_ARGS[*]}"
cmake "${CMAKE_ARGS[@]}"

info "Building ($JOBS jobs)"
cmake --build "$BUILD_DIR" -j"$JOBS"

# --- Run ---
if [[ "$RUN" == true ]]; then
    BIN="$BUILD_DIR/DAGReader"
    [[ -x "$BIN" ]] || die "binary not found: $BIN"
    "$BIN"
fi

info "Done."