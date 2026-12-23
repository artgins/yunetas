#!/bin/bash
#
#   install-dependencies.sh
#
#   Install the OS packages needed to build Yunetas from source.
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
#   linter still go to the ~/.local of the caller ($SUDO_USER), not root's.
#
#   Usage:
#       ./install-dependencies.sh            # install everything
#       ./install-dependencies.sh --no-sudo  # print the package manager
#                                            # command without running it
#
#   Re-runnable: installing already-present packages is a no-op.
#

set -euo pipefail

#----------------------------------------#
#   Parse args
#----------------------------------------#
RUN_SUDO=1
for arg in "$@"; do
    case "$arg" in
        --no-sudo)
            RUN_SUDO=0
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
echo "✅ Dependencies installed."
if [[ -f "$SDK_DIR/.config" ]]; then
    echo "   Next: source yunetas-env.sh && ./set_compiler.sh"
    echo "   (the .config is there: yunetas menuconfig only to change it)"
else
    echo "   Next: yunetas menuconfig, then source yunetas-env.sh && ./set_compiler.sh"
fi
