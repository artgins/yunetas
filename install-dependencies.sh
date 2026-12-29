#!/bin/bash
#
#   install-dependencies.sh
#
#   Install the OS packages needed to build Yunetas from source, and the
#   tools of the JavaScript part and of the docs: Node.js LTS (with nvm) and
#   mystmd.
#
#   Supports two distro families, auto-detected from /etc/os-release:
#       - Debian / Ubuntu        (apt-get)
#       - RHEL / Rocky / Alma / Fedora / CentOS Stream  (dnf)
#
#   It does NOT build Yunetas. After this finishes, follow the
#   "Build from source" steps in docs/doc.yuneta.io/installation.md:
#       source yunetas-env.sh
#       ./set_compiler.sh
#       yunetas menuconfig
#       cd kernel/c/linux-ext-libs && ./extrae.sh && ./configure-libs.sh
#       yunetas init && yunetas build && yunetas test
#
#   Run it as the user that builds, without sudo: it calls sudo for the
#   package manager. Run with sudo, pipx, the yunetas CLI and the docs
#   linter still go to the ~/.local of the caller ($SUDO_USER), not root's,
#   and nvm to the ~/.nvm of the caller.
#
#   Usage:
#       ./install-dependencies.sh            # install everything
#       ./install-dependencies.sh --no-sudo  # print the package manager
#                                            # command without running it
#       ./install-dependencies.sh --no-js    # without Node.js and mystmd: a
#                                            # server that builds only C
#       ./install-dependencies.sh --js       # with them, as with no option
#       ./install-dependencies.sh --only-js  # only Node.js and mystmd: no
#                                            # package of the distro, no CLI,
#                                            # and no sudo
#
#   Of --js, --no-js and --only-js, the last one counts.
#
#   Re-runnable: installing already-present packages is a no-op.
#

set -euo pipefail

#----------------------------------------#
#   Parse args
#----------------------------------------#
RUN_SUDO=1
WITH_JS=1
ONLY_JS=0
for arg in "$@"; do
    case "$arg" in
        --no-sudo)
            RUN_SUDO=0
            ;;
        --js)
            WITH_JS=1
            ONLY_JS=0
            ;;
        --no-js)
            WITH_JS=0
            ONLY_JS=0
            ;;
        --only-js)
            WITH_JS=1
            ONLY_JS=1
            ;;
        -h|--help)
            grep '^#' "$0" | sed 's/^#//'
            exit 0
            ;;
        *)
            echo "Unknown argument: $arg" >&2
            exit 1
            ;;
    esac
done

SUDO="sudo"
if [[ "$RUN_SUDO" -eq 0 || "$(id -u)" -eq 0 ]]; then
    SUDO=""
fi

#----------------------------------------#
#   The user of pipx and the CLI
#----------------------------------------#
#   pipx, the CLI and the docs linter live in a ~/.local: that of the user
#   who builds. Under sudo it is the caller; root with no sudo caller (a
#   container) keeps them. Up to 7.34.11 `sudo ./install-dependencies.sh`
#   put them in /root/.local.
BUILD_USER=""
if [[ "$(id -u)" -eq 0 && -n "${SUDO_USER:-}" && "${SUDO_USER}" != "root" ]]; then
    BUILD_USER="$SUDO_USER"
fi
as_build_user() {
    if [[ -n "$BUILD_USER" ]]; then
        sudo -u "$BUILD_USER" -H "$@"
    else
        "$@"
    fi
}

#   pipx: a command, or the module that pip installed. Under sudo the PATH
#   is sudo's: a pipx that pip put in ~/.local/bin is found as the module.
PIPX=""
find_pipx() {
    PIPX=""
    if as_build_user sh -c 'command -v pipx' >/dev/null 2>&1; then
        PIPX="pipx"
    elif as_build_user python3 -m pipx --version >/dev/null 2>&1; then
        PIPX="python3 -m pipx"
    fi
}

#----------------------------------------#
#   Node.js and mystmd (the JavaScript part and the docs)
#----------------------------------------#
#   nvm and not the package of the distro: the tests of gobj-js and gobj-ui
#   need Node 22.22.2 or later, which not every supported distro has, and
#   `npm install -g` needs root with the node of the distro. A node of the
#   user that is new enough stays.
#   It runs in a bash of its own: nvm.sh does not work under `set -eu`.
#   `nvm install -b`: binaries only. With no binary for the machine
#   (riscv64), nvm builds Node from source, which takes hours.
NVM_VERSION="v0.42.0"
NODE_MIN="22.22.2"
install_js_tools() {
    local nvm_version="$1" node_min="$2" installer new_node=0
    export NVM_DIR="$HOME/.nvm"
    if [ -s "$NVM_DIR/nvm.sh" ]; then
        . "$NVM_DIR/nvm.sh"
    fi

    if command -v node >/dev/null 2>&1 \
            && printf '%s\n%s\n' "$node_min" "$(node -p process.versions.node)" | sort -V -C; then
        echo "    node $(node --version) is already installed."
    else
        if ! command -v nvm >/dev/null 2>&1; then
            installer="$(mktemp)" || return 1
            if ! curl -fsSL -o "$installer" "https://raw.githubusercontent.com/nvm-sh/nvm/${nvm_version}/install.sh" \
                    || ! bash "$installer"; then
                echo "❌ Cannot install nvm ${nvm_version}." >&2
                rm -f "$installer"
                return 1
            fi
            rm -f "$installer"
            . "$NVM_DIR/nvm.sh"
        fi
        if ! nvm install -b --lts; then
            echo "❌ nvm cannot install Node.js LTS (is there a binary for $(uname -m)?)." >&2
            return 1
        fi
        nvm alias default 'lts/*' >/dev/null
        new_node=1
    fi
    if ! node --version >/dev/null 2>&1; then
        echo "❌ Node.js is installed and does not start:" >&2
        node --version >/dev/null || true
        echo "   If it names libatomic.so.1, install its package: libatomic1 on Debian and" >&2
        echo "   Ubuntu, libatomic on RHEL. Then run this script again." >&2
        return 1
    fi

    if command -v myst >/dev/null 2>&1; then
        echo "    myst is already installed."
    elif ! npm install -g mystmd; then
        echo "❌ npm cannot install mystmd, which builds the docs." >&2
        return 1
    fi
    if [ "$new_node" -eq 1 ]; then
        echo "👉 Open a new terminal to have node $(node --version) in the PATH."
    fi
    return 0
}

install_js_tools_of_build_user() {
    echo "📦 Installing Node.js LTS (nvm) and mystmd for ${BUILD_USER:-$(id -un)}..."
    as_build_user bash -c "$(declare -f install_js_tools); cd; install_js_tools \"\$@\"" _ \
        "$NVM_VERSION" "$NODE_MIN"
}

if [[ "$ONLY_JS" -eq 1 ]]; then
    if ! install_js_tools_of_build_user; then
        echo "❌ Node.js and mystmd are not complete (see above)." >&2
        exit 1
    fi
    echo "✅ Node.js and mystmd installed."
    exit 0
fi

#----------------------------------------#
#   Detect distro family
#----------------------------------------#
if [[ ! -r /etc/os-release ]]; then
    echo "❌ /etc/os-release not found; cannot detect the distribution." >&2
    exit 1
fi

# shellcheck disable=SC1091
. /etc/os-release

FAMILY=""
case " ${ID:-} ${ID_LIKE:-} " in
    *" debian "*|*" ubuntu "*)
        FAMILY="debian"
        ;;
    *" rhel "*|*" fedora "*|*" centos "*)
        FAMILY="rhel"
        ;;
esac

if [[ -z "$FAMILY" ]]; then
    echo "❌ Unsupported distribution: ID='${ID:-?}' ID_LIKE='${ID_LIKE:-?}'." >&2
    echo "   Supported families: Debian/Ubuntu and RHEL/Rocky/Alma/Fedora." >&2
    echo "   Install the equivalent of the package list in" >&2
    echo "   docs/doc.yuneta.io/installation.md by hand." >&2
    exit 1
fi

echo "================================================="
echo "🔧 Detected distribution: ${PRETTY_NAME:-$ID}  (family: $FAMILY)"
echo "================================================="

#----------------------------------------#
#   Debian / Ubuntu
#----------------------------------------#
if [[ "$FAMILY" == "debian" ]]; then
    DEB_PKGS=(
        git mercurial make cmake ninja-build
        gcc clang g++
        python3-dev python3-pip python3-setuptools
        python3-tk python3-wheel python3-venv python3-websockets
        libjansson-dev libpcre2-dev liburing-dev
        zlib1g-dev libssl-dev
        perl dos2unix tree curl wget
        postgresql-server-dev-all libpq-dev
        kconfig-frontends telnet pipx
        patch gettext fail2ban rsync
        build-essential pkg-config ca-certificates linux-libc-dev
    )

    echo "📦 Installing ${#DEB_PKGS[@]} packages with apt-get..."
    $SUDO apt-get update
    $SUDO apt-get -y install --no-install-recommends "${DEB_PKGS[@]}"
fi

#----------------------------------------#
#   RHEL / Rocky / Alma / Fedora
#----------------------------------------#
if [[ "$FAMILY" == "rhel" ]]; then
    #
    #   Several packages live in EPEL (mercurial, ninja-build, telnet,
    #   fail2ban, python3-wheel) and CRB / CodeReady Builder
    #   (liburing-devel). Enable both before installing.
    #
    #   Fedora ships everything in the main repos and has no CRB, so the
    #   enable steps are skipped there.
    #
    if [[ "${ID:-}" != "fedora" ]]; then
        echo "📦 Enabling EPEL..."
        $SUDO dnf -y install epel-release || true

        echo "📦 Enabling CRB (CodeReady Builder)..."
        if command -v crb >/dev/null 2>&1; then
            $SUDO crb enable || true
        else
            # Repo id is 'crb' on RHEL 9 / Rocky 9 / Alma 9,
            # 'powertools' on the EL8 line.
            $SUDO dnf config-manager --set-enabled crb 2>/dev/null \
                || $SUDO dnf config-manager --set-enabled powertools 2>/dev/null \
                || true
        fi
    fi

    #
    #   RHEL package names mapped from the Debian list. Notes:
    #     - jansson-devel / liburing-devel / pcre2-devel / openssl-devel
    #       are dev headers; Yunetas builds its own static copies of
    #       jansson/liburing/openssl/pcre2/ncurses under
    #       kernel/c/linux-ext-libs (outputs_ext/), so these are only
    #       needed for the dynamically-linked nginx and for
    #       convenience. They are kept to mirror the Debian list.
    #     - python3-venv has no separate package on RHEL; venv ships with
    #       python3.
    #     - kconfig-frontends has no RHEL package; menuconfig comes with
    #       the yunetas CLI below (kconfiglib is its dependency).
    #     - curl is already present as curl-minimal; not requested here to
    #       avoid the curl/curl-minimal swap prompt.
    #     - glibc-static / libstdc++-static / libxcrypt-static (CRB) provide
    #       libc.a / libstdc++.a / libcrypt.a, needed for the default
    #       CONFIG_FULLY_STATIC=y build (-lc / -lstdc++ / -lcrypt). On Debian
    #       these static archives ship inside libc6-dev / build-essential.
    #     - rpm-build gives rpmbuild: `yunetas package` (and the build-package
    #       of agent22) makes the .rpm of a source node with it. On Debian
    #       dpkg-deb is part of dpkg, which every system has.
    #
    RHEL_PKGS=(
        git mercurial make cmake ninja-build
        gcc clang gcc-c++
        python3-devel python3-pip python3-setuptools
        python3-tkinter python3-wheel python3-websockets
        jansson-devel pcre2-devel liburing-devel
        zlib-devel openssl-devel
        perl dos2unix tree wget
        libpq-devel
        telnet
        patch gettext fail2ban rsync
        pkgconf-pkg-config ca-certificates glibc-devel kernel-headers
        glibc-static libstdc++-static libxcrypt-static
        rpm-build
    )

    echo "📦 Installing ${#RHEL_PKGS[@]} packages with dnf..."
    $SUDO dnf -y install "${RHEL_PKGS[@]}"

    #
    #   pipx is installed apart: EPEL 9 had it (pipx-1.2.1) and dropped it in
    #   2026, and in the list above one missing package stops dnf for all of
    #   them. Nothing when the user has it; else the package of the distro
    #   when a repo has it (Fedora), else pip, for this user only (~/.local).
    #   dnf is asked first with list: an install of a package that no repo
    #   has prints an "Error:" on every run.
    #
    find_pipx
    if [[ -n "$PIPX" ]]; then
        echo "📦 pipx is already installed for ${BUILD_USER:-$(id -un)}."
    elif $SUDO dnf -q list --available pipx >/dev/null 2>&1; then
        $SUDO dnf -y install pipx || true
    else
        echo "📦 pipx is in no enabled repo; installing it with pip for ${BUILD_USER:-$(id -un)}..."
        as_build_user python3 -m pip install --user pipx || true
    fi
fi

#----------------------------------------#
#   Common: pipx
#----------------------------------------#
find_pipx

#   pipx ensurepath only when the directory of the commands of pipx is not
#   in the PATH of a login shell of the user: when it is, ensurepath only
#   prints a warning. A profile puts it there on most systems
#   (/etc/profile.d/yuneta.sh, the ~/.profile of Debian, the ~/.bashrc of
#   RHEL).
pipx_bin_in_user_path() {
    local bin_dir user_path
    bin_dir="$(as_build_user $PIPX environment --value PIPX_BIN_DIR 2>/dev/null)" || bin_dir=""
    if [[ -z "$bin_dir" ]]; then
        bin_dir="$(as_build_user sh -c 'printf "%s" "$HOME/.local/bin"')"
    fi
    user_path="$(as_build_user bash -lc 'printf "%s" "$PATH"' 2>/dev/null)" || user_path=""
    case ":${user_path}:" in
        *":${bin_dir}:"*)
            return 0
            ;;
    esac
    return 1
}

#----------------------------------------#
#   Common: the yunetas CLI (menuconfig comes with it)
#----------------------------------------#
echo "📦 Installing the yunetas CLI via pipx for ${BUILD_USER:-$(id -un)} (yunetas menuconfig, kconfiglib with it)..."
if [[ -n "$PIPX" ]]; then
    as_build_user $PIPX install yunetas || as_build_user $PIPX upgrade yunetas || true
    if ! pipx_bin_in_user_path; then
        as_build_user $PIPX ensurepath || true
    fi
else
    echo "⚠️  pipx not on PATH; install the yunetas CLI manually:" >&2
    echo "    python3 -m pip install --user yunetas" >&2
fi

#----------------------------------------#
#   Common: plain-English check of the docs
#----------------------------------------#
echo "📦 Installing myst-plain-lint (docs linter) via pipx..."
if [[ -n "$PIPX" ]]; then
    as_build_user $PIPX install git+https://github.com/artgins/myst-plain-english \
        || as_build_user $PIPX upgrade myst-plain-english || true
else
    echo "⚠️  pipx not on PATH; install myst-plain-lint manually:" >&2
    echo "    pipx install git+https://github.com/artgins/myst-plain-english" >&2
fi

#----------------------------------------#
#   Common: Node.js and mystmd
#----------------------------------------#
JS_FAILED=0
if [[ "$WITH_JS" -eq 1 ]]; then
    install_js_tools_of_build_user || JS_FAILED=1
fi

#----------------------------------------#
#   RHEL: warn if io_uring is disabled
#----------------------------------------#
#   Yuneta's event loop (yev_loop) is io_uring-based. RHEL/Rocky/Alma 9
#   ship kernel.io_uring_disabled=2 (fully disabled), so every yuno aborts
#   at startup. We only WARN here — re-enabling it is a host security
#   decision left to the operator, not something a dep installer should do
#   silently.
if [[ "$FAMILY" == "rhel" ]]; then
    IOURING_STATE=$(sysctl -n kernel.io_uring_disabled 2>/dev/null || echo "")
    if [[ "$IOURING_STATE" == "1" || "$IOURING_STATE" == "2" ]]; then
        echo ""
        echo "⚠️  io_uring is disabled (kernel.io_uring_disabled=$IOURING_STATE)."
        echo "    Yuneta's event loop needs io_uring. Enable it before running:"
        echo "      echo 'kernel.io_uring_disabled = 0' | sudo tee /etc/sysctl.d/99-yuneta-iouring.conf"
        echo "      sudo sysctl --system"
    fi
fi

#   A node made from a package has the .config of the release already
SDK_DIR="$(cd "$(dirname "$0")" && pwd)"
echo ""
if [[ "$JS_FAILED" -eq 1 ]]; then
    echo "⚠️  The JavaScript part is not complete (see the ❌ above). The C build does"
    echo "   not need it. The web apps and the docs do: run this script again, with --only-js."
fi
echo "✅ Dependencies installed."
if [[ -f "$SDK_DIR/.config" ]]; then
    echo "   Next: source yunetas-env.sh && ./set_compiler.sh"
    echo "   (the .config is there: yunetas menuconfig only to change it)"
else
    echo "   Next: yunetas menuconfig, then source yunetas-env.sh && ./set_compiler.sh"
fi
