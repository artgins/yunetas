#!/bin/sh
#
# Yuneta installer — one command, one flow, both distro families.
#
# Detects the distro (Debian/Ubuntu -> apt, RHEL/Rocky/Alma/Fedora -> dnf),
# pulls the matching package (.deb / .rpm) from a GitHub Release, installs it,
# installs certbot (TLS for the bundled web server), and then installs the full
# developer toolchain (git, mercurial, clang, gcc, cmake, ninja, wget, pipx, ...)
# so the box can build yunos right away. No second script for the user to
# remember — it all happens in this one run.
#
# On RHEL it first enables EPEL + CRB, because mercurial / ninja-build / pipx
# and the -devel/-static packages live there, and dnf cannot pull a package
# from a repo it enables in the same transaction.
#
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/artgins/yunetas/main/install.sh | sudo sh
#
# Pin a version (must exist as a GitHub Release):
#   ... | sudo sh -s -- 7.5.7
#
# Runtime only (skip the developer toolchain — pure deployment box):
#   ... | sudo sh -s -- --runtime-only
#
# Environment overrides:
#   YUNETA_REPO          GitHub repo, default "artgins/yunetas"
#   YUNETA_TAG           Release tag, default "latest" (or a positional arg)
#   YUNETA_RUNTIME_ONLY  "1" to skip the developer toolchain
#   YUNETA_REQUIRE_SHA256 "1" to refuse a release that publishes no SHA256SUMS
#                        (before 7.31.27); with it, the package is always checked
#

set -eu

REPO="${YUNETA_REPO:-artgins/yunetas}"
TAG="${YUNETA_TAG:-latest}"
RUNTIME_ONLY="${YUNETA_RUNTIME_ONLY:-0}"

# ----- Parse args (flags + optional version) --------------------------------
for arg in "$@"; do
    case "$arg" in
        --runtime-only)
            RUNTIME_ONLY=1
            ;;
        -h|--help)
            echo "Yuneta installer. Usage:"
            echo "  curl -fsSL .../install.sh | sudo sh [-s -- [VERSION] [--runtime-only]]"
            echo "  VERSION        a published Release tag (default: latest)"
            echo "  --runtime-only skip the developer toolchain"
            exit 0
            ;;
        -*)
            echo "ERROR: unknown option '$arg'." >&2
            exit 1
            ;;
        *)
            TAG="$arg"
            ;;
    esac
done

# ----- Root check -----------------------------------------------------------
if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: this installer must run as root (use sudo)." >&2
    exit 1
fi

# ----- Detect distro family -------------------------------------------------
ID=""
ID_LIKE=""
if [ -r /etc/os-release ]; then
    # shellcheck disable=SC1091
    . /etc/os-release
fi
FAMILY=""
case " ${ID:-} ${ID_LIKE:-} " in
    *" debian "*|*" ubuntu "*)
        FAMILY="debian"
        ;;
    *" rhel "*|*" fedora "*|*" centos "*)
        FAMILY="rhel"
        ;;
esac
if [ -z "$FAMILY" ]; then
    echo "ERROR: unsupported distribution (ID='${ID:-?}')." >&2
    echo "       Supported: Debian/Ubuntu and RHEL/Rocky/Alma/Fedora." >&2
    echo "       Build from source: https://doc.yuneta.io/installation/" >&2
    exit 1
fi

# ----- The target of this machine ---------------------------------------------
#
# A package made on a node by `yunetas package` has the target of that node in
# its name, the ID and VERSION_ID of its os-release:
# yuneta-agent-7.32.6-1-amd64-debian-12.deb. The packages of the release
# workflow have the plain name, yuneta-agent-7.32.6-1-amd64.deb, and are built
# for one target each (Debian 13 for the .deb, Rocky 9 for the .rpm). The
# package of the target of this machine comes first: its archives and its web
# server are tied to the glibc of that target.
#
TARGET=""
case "${ID:-}" in
    ""|*[!a-z0-9._-]*)
        ;;
    *)
        case "${VERSION_ID:-}" in
            ""|*[!A-Za-z0-9._]*)
                ;;
            *)
                TARGET="${ID}-${VERSION_ID}"
                ;;
        esac
        ;;
esac
TARGET_RX=$(printf '%s' "$TARGET" | sed 's/\./\\./g')
TARGET_ASSET_RE=""

# ----- Detect architecture & package flavour --------------------------------
ARCH_RAW=$(uname -m)
if [ "$FAMILY" = "debian" ]; then
    EXT="deb"
    case "$ARCH_RAW" in
        x86_64|amd64)
            PKGARCH="amd64"
            ;;
        armv6l|armv7l)
            PKGARCH="armhf"
            ;;
        riscv64)
            PKGARCH="riscv64"
            ;;
        *)
            PKGARCH=""
            ;;
    esac
    ASSET_RE="https://github.com/${REPO}/releases/download/[^\"]*yuneta-agent-[^\"]*-${PKGARCH}\.deb"
    if [ -n "$TARGET" ]; then
        TARGET_ASSET_RE="https://github.com/${REPO}/releases/download/[^\"]*yuneta-agent-[^\"]*-${PKGARCH}-${TARGET_RX}\.deb"
    fi
else
    EXT="rpm"
    case "$ARCH_RAW" in
        x86_64|amd64)
            PKGARCH="x86_64"
            ;;
        aarch64|arm64)
            PKGARCH="aarch64"
            ;;
        riscv64)
            PKGARCH="riscv64"
            ;;
        *)
            PKGARCH=""
            ;;
    esac
    ASSET_RE="https://github.com/${REPO}/releases/download/[^\"]*yuneta-agent-[^\"]*\.${PKGARCH}\.rpm"
    if [ -n "$TARGET" ]; then
        TARGET_ASSET_RE="https://github.com/${REPO}/releases/download/[^\"]*yuneta-agent-[^\"]*\.${PKGARCH}-${TARGET_RX}\.rpm"
    fi
fi
if [ -z "$PKGARCH" ]; then
    echo "ERROR: no published ${EXT} for arch '$ARCH_RAW'." >&2
    echo "       Build from source: https://doc.yuneta.io/installation/" >&2
    exit 1
fi

# ----- Sanity: required commands --------------------------------------------
if [ "$FAMILY" = "debian" ]; then
    REQ="curl dpkg apt-get"
else
    REQ="curl dnf rpm"
fi
for cmd in $REQ; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "ERROR: required command '$cmd' not found in PATH." >&2
        exit 1
    fi
done

# ----- RHEL: enable EPEL + CRB before installing ----------------------------
# The package's weak deps (pipx, fail2ban) and the developer toolchain
# (mercurial, ninja-build, pipx, -devel/-static) live in EPEL/CRB. dnf cannot
# pull a package from a repo it enables in the same transaction, so enable them
# up front, in this flow — not as a separate step the user has to remember.
if [ "$FAMILY" = "rhel" ] && [ "${ID:-}" != "fedora" ]; then
    echo "[i] Enabling EPEL + CRB..."
    dnf -y install epel-release || true
    if command -v crb >/dev/null 2>&1; then
        crb enable || true
    else
        dnf config-manager --set-enabled crb 2>/dev/null \
            || dnf config-manager --set-enabled powertools 2>/dev/null \
            || true
    fi
fi

# ----- Locate the asset URL -------------------------------------------------
if [ "$TAG" = "latest" ]; then
    API_URL="https://api.github.com/repos/${REPO}/releases/latest"
else
    API_URL="https://api.github.com/repos/${REPO}/releases/tags/${TAG}"
fi

echo "[i] Querying release: $API_URL"
JSON=$(curl -fsSL "$API_URL") || {
    echo "ERROR: failed to query release '${TAG}' for ${REPO}." >&2
    exit 1
}

# Highest packaging revision, not the first one the API happens to return.
#
# One release tag can carry several packages: a packaging revision bumps only
# RELEASE, so yuneta-agent-7.9.11-1 and -2 hang off the same 7.9.11 tag. The
# API lists assets in UPLOAD order, so `head -n1` picked the OLDEST -- this
# installer fetched 7.9.11-1 the morning after -2 was published, and reported
# success while installing a package without the logrotate and fail2ban config
# that was the whole point of the revision.
#
# sort -V compares the numbers as numbers, so revision 10 sorts after 2 the way
# a plain sort would not.
#
# The package of the target of this machine first (see above), then the one
# with the plain name. Neither expression matches a name of the other kind.
ASSET_URL=""
if [ -n "$TARGET_ASSET_RE" ]; then
    ASSET_URL=$(printf '%s' "$JSON" | grep -o "$TARGET_ASSET_RE" | sort -V | tail -n1)
    if [ -n "$ASSET_URL" ]; then
        echo "[i] Release '${TAG}' has a package made for ${TARGET}."
    fi
fi
if [ -z "$ASSET_URL" ]; then
    ASSET_URL=$(printf '%s' "$JSON" | grep -o "$ASSET_RE" | sort -V | tail -n1)
fi
if [ -z "$ASSET_URL" ]; then
    echo "ERROR: no '${PKGARCH}' ${EXT} asset found in release '${TAG}'." >&2
    echo "       See https://github.com/${REPO}/releases for what's published." >&2
    echo "       Or build from source: https://doc.yuneta.io/installation/" >&2
    exit 1
fi

# ----- Refuse a node that builds from source, unless forced ------------------
#
# The package's preinst/%pre refuses this on its own; the check is repeated
# here so the refusal is the LAST thing on screen instead of the first of
# three. Reaching it through apt means the message is followed by apt's own
# error, then the `dpkg -i` fallback failing the same way, then `apt-get -f`:
# by the time it stops, the reason has scrolled away.
#
# Fail before downloading anything.
_yb=/yuneta/development/yunetas
if [ -d "${_yb}/kernel" ] && [ -e "${_yb}/.git" ] &&
        [ "${YUNETAS_FORCE_OVER_SOURCE:-0}" != "1" ] &&
        [ ! -e /etc/yuneta/allow-package-over-source ]; then
    cat >&2 <<'WARN'

  =====================================================================
   REFUSED: this node builds Yuneta from source
  =====================================================================

   /yuneta/development/yunetas holds the sources (kernel/ and .git), so
   this node builds its own SDK. Installing the package here overwrites
   outputs/ and outputs_ext/ with artefacts built elsewhere, against a
   different glibc -- and a static link takes those without complaining
   and corrupts its heap at run time.

   To install anyway, say so:

       curl -fsSL <url> | sudo YUNETAS_FORCE_OVER_SOURCE=1 sh

   (the variable AFTER sudo -- sudo drops it otherwise), or make it
   stick for this node:

       sudo touch /etc/yuneta/allow-package-over-source

   and then REBUILD EVERYTHING, external libraries FIRST:

       cd /yuneta/development/yunetas
       source yunetas-env.sh
       cd kernel/c/linux-ext-libs && ./extrae.sh && ./configure-libs.sh
       cd /yuneta/development/yunetas
       yunetas init
       yunetas clean && yunetas build

  =====================================================================

WARN
    exit 1
fi

# The package scripts read it too, and they run as children of apt/dnf, so it
# has to be in the environment and not just in this shell.
export YUNETAS_FORCE_OVER_SOURCE

# ----- Download & install the package ---------------------------------------
#
# The package is about 350 MB. /tmp is a tmpfs on Debian 13, so a download
# there is held in RAM, and a board of 2 GB runs short of memory. /var/tmp is
# on disk. A signal ends the script through its EXIT trap, which removes the
# download.
TMP=$(mktemp -d /var/tmp/yuneta-install.XXXXXX) || {
    echo "ERROR: cannot create a directory in /var/tmp for the download." >&2
    exit 1
}
trap 'rm -rf "$TMP"' EXIT
trap 'exit 130' INT TERM HUP
PKG="${TMP}/$(basename "$ASSET_URL")"

# Seconds since the boot: a clock set by NTP does not move them.
uptime_seconds() {
    read -r up_seconds up_idle < /proc/uptime
    printf '%s' "${up_seconds%%.*}"
}

# One curl for each attempt, on the same file: --continue-at asks for the bytes
# that are missing. It is not --retry of curl: --retry does not repeat a
# transfer that is cut (18), and each retry goes back to the byte where that
# curl started, so a link that cuts never brings a big package. The download
# goes on while the file grows. It ends after 5 attempts in a row with no new
# byte, at a cut after 2 hours, or at once when the failure is final (a 404, a
# certificate, a disk with no space).
#
# /usr/libexec/yuneta/install-package has the same loop in its download_url().
download() {    # url file
    most=0
    idle=0
    end=$(($(uptime_seconds) + 7200))
    while :; do
        rc=0
        http=$(curl -fsSL --connect-timeout 30 --speed-limit 1024 --speed-time 120 \
            --write-out '%{http_code}' --continue-at - -o "$2" "$1") || rc=$?
        if [ "$rc" -eq 0 ]; then
            return 0
        fi
        size=$(stat -c %s "$2" 2>/dev/null) || size=0
        if [ "$http" = "416" ] && [ "$size" -gt 0 ]; then
            return 0    # the server has no byte after these: the sha256 decides
        fi

        case "${rc}:${http}" in
            5:*|6:*|7:*|16:*|18:*|28:*|33:*|35:*|52:*|55:*|56:*|92:*)
                ;;
            22:408|22:429|22:500|22:502|22:503|22:504)
                ;;
            *)
                return 1
                ;;
        esac
        if [ "$size" -gt "$most" ]; then
            most="$size"
            idle=0
            pause=5
        else
            idle=$((idle + 1))
            pause=$((idle * 10))
        fi
        if [ "$idle" -ge 5 ] || [ "$(uptime_seconds)" -ge "$end" ]; then
            return 1
        fi
        if [ "$rc" -eq 33 ]; then
            rm -f "$2"    # the server does not continue a download: start again
            size=0
        fi
        echo "[!] The download was cut: it continues at byte ${size} in ${pause} s." >&2
        sleep "$pause"
    done
}

echo "[i] Downloading $(basename "$PKG")"
if ! download "$ASSET_URL" "$PKG"; then
    echo "ERROR: cannot download ${ASSET_URL}: nothing installed." >&2
    exit 1
fi

# ----- Check the package against the SHA256SUMS of its release --------------
#
# Every release from 7.31.27 on publishes SHA256SUMS, one "<hash>  <file>"
# line for each package. The package is installed only if its sha256 is the
# one of its line. A SHA256SUMS that does not name the package is a refusal
# too: the file was made for these packages, so a missing line is not normal.
# An older release has no SHA256SUMS: the package is installed unchecked,
# with a warning, unless YUNETA_REQUIRE_SHA256=1 asks to refuse it.
PKG_NAME=$(basename "$PKG")
SUMS_URL=$(printf '%s' "$JSON" |
    grep -o "https://github.com/${REPO}/releases/download/[^\"]*/SHA256SUMS" | head -n1)
if [ -n "$SUMS_URL" ]; then
    if ! command -v sha256sum >/dev/null 2>&1; then
        echo "ERROR: 'sha256sum' not found: cannot check ${PKG_NAME} against SHA256SUMS." >&2
        exit 1
    fi
    if ! download "$SUMS_URL" "${TMP}/SHA256SUMS"; then
        echo "ERROR: cannot download ${SUMS_URL}: ${PKG_NAME} not installed." >&2
        exit 1
    fi
    EXPECTED=$(awk -v f="$PKG_NAME" '{n = $2; sub(/^\*/, "", n)} n == f {print $1}' "${TMP}/SHA256SUMS" | head -n1)
    if [ -z "$EXPECTED" ]; then
        echo "ERROR: the SHA256SUMS of release '${TAG}' has no line for ${PKG_NAME}:" >&2
        echo "       not installed." >&2
        exit 1
    fi
    GOT=$(sha256sum "$PKG" | awk '{print $1}')
    if [ "$GOT" != "$EXPECTED" ]; then
        echo "ERROR: ${PKG_NAME} does NOT have the sha256 of its release: not installed." >&2
        echo "       expected ${EXPECTED}" >&2
        echo "       got      ${GOT}" >&2
        exit 1
    fi
    echo "[✓] sha256 of ${PKG_NAME} matches the SHA256SUMS of its release."
elif [ "${YUNETA_REQUIRE_SHA256:-0}" = "1" ]; then
    echo "ERROR: release '${TAG}' publishes no SHA256SUMS (YUNETA_REQUIRE_SHA256=1):" >&2
    echo "       ${PKG_NAME} not installed." >&2
    exit 1
else
    echo "[!] Release '${TAG}' publishes no SHA256SUMS (releases before 7.31.27):" >&2
    echo "    ${PKG_NAME} is installed WITHOUT a check of its sha256." >&2
fi

# apt fetches as the unprivileged '_apt' user even for a local file. mktemp
# gives us a 0700 root-owned dir it cannot traverse, so apt drops its sandbox
# and says so in an N: line. Nothing breaks, but the warning is noise on an
# otherwise clean install — let '_apt' read the file instead.
chmod 0755 "$TMP"
chmod 0644 "$PKG"

# The node's web server choice, seeded here when the node has none. The
# packages of 7.12.0-7.30.26 name a variable of the BUILD in their postinst /
# %post, where it does not exist, so the first install on a fresh node (no
# /etc/yuneta/webserver yet) died on "WEB_CHOICE: parameter not set" and left
# the package unconfigured. Seeding the same default they would have written
# lets those packages install; a node that already has its choice keeps it.
# The packages after 7.34.0 have one web server, nginx, and remove the file.
if [ ! -e /etc/yuneta/webserver ]; then
    mkdir -p /etc/yuneta
    printf '%s\n' "nginx" > /etc/yuneta/webserver
    chmod 0644 /etc/yuneta/webserver
    echo "[i] Seeded /etc/yuneta/webserver: nginx"
fi

# The version of the package that the node has, and the one of a package file.
installed_version() {
    if [ "$FAMILY" = "debian" ]; then
        dpkg-query -W -f='${db:Status-Status} ${Version}\n' yuneta-agent 2>/dev/null |
            sed -n -e 's/^installed //p' -e 's/^triggers-[a-z]* //p'
    else
        rpm -q --qf '%{VERSION}-%{RELEASE}\n' yuneta-agent 2>/dev/null | grep -v ' '
    fi
}
version_of_file() {
    if [ "$FAMILY" = "debian" ]; then
        dpkg-deb -f "$1" Version
    else
        rpm -qp --qf '%{VERSION}-%{RELEASE}\n' "$1" 2>/dev/null
    fi
}

echo "[i] Installing $(basename "$PKG")"
if [ "$FAMILY" = "debian" ]; then
    # Refresh the package index FIRST. A freshly imaged node carries whatever
    # index its image was built with, and Debian keeps only the current version
    # of each package in the pool: apt then asks for a superseded file and gets
    # a 404 ("rsync 3.4.1+ds1-5+deb13u1" when the mirror already serves
    # +deb13u4), the dependencies go unmet, and the agent is left unconfigured.
    # Re-running the installer did NOT recover, because nothing here refreshed
    # the index -- the node stayed stuck until someone ran `apt update` by hand.
    # `|| true`: a mirror hiccup here should not stop an install that may still
    # succeed from the cached index.
    echo "[i] Refreshing the apt package index…"
    apt-get update -y || echo "[!] 'apt-get update' failed; continuing with the cached index." >&2

    # apt-get resolves the package's deps from a local file (needs a path with a
    # '/', which $PKG always has). `dpkg -i` cannot: it leaves the package
    # unconfigured and prints a wall of dependency errors on every clean install
    # — `gdb` did exactly that on 7.8.5. The dpkg path stays only as a fallback
    # for an apt too old to take a file argument.
    # NON-INTERACTIVE, and not as a precaution: this installer is meant to be
    # run as `curl ... | sudo sh`, which leaves dpkg with no stdin at all. A
    # single conffile question is then fatal -- dpkg reads EOF, aborts with
    # "end of file on stdin at conffile prompt", and leaves the package half
    # configured. It happened on 7.11.0 on three nodes at once, because
    # /etc/logrotate.d/yuneta had been deployed by hand before it shipped in
    # the package: dpkg does not own it there, so it asks whether to keep it.
    #
    # confdef + confold is the conservative pair: never ask, and keep whatever
    # the node has when the two differ. Overwriting would be worse -- the same
    # list holds /etc/sudoers.d/90-yuneta and the agent's init script.
    APT_CONF_OPTS="-o Dpkg::Options::=--force-confdef -o Dpkg::Options::=--force-confold"
    export DEBIAN_FRONTEND=noninteractive

    if ! apt-get install -y $APT_CONF_OPTS "$PKG"; then
        dpkg -i --force-confdef --force-confold "$PKG" ||
            apt-get install -y -f $APT_CONF_OPTS
    fi

    # A conffile the node keeps is not an error, but it IS something the
    # operator has to know: the version in the package did not land.
    if dpkg-query -W -f='${Conffiles}\n' yuneta-agent 2>/dev/null |
            tr ' ' '\n' | grep -q obsolete; then
        echo "[!] Some config files were kept as they are on this node; the" >&2
        echo "    versions from the package did not land. Compare with:" >&2
        echo "    dpkg-query -W -f='\${Conffiles}\\n' yuneta-agent" >&2
    fi
else
    # dnf resolves the package's deps from the now-enabled repos.
    dnf -y install "$PKG"
fi

# Ask the node, not the exit code. With nothing broken, `apt-get install -f`
# ends well although `dpkg -i` failed (a preinst that refuses, a full disk), and
# dnf ends well when the node has a newer version: the old one goes on.
# The same version again is "installed" too: the node has it, but its files did
# not have to come again.
WANTED=$(version_of_file "$PKG") || WANTED=""
HAVE=$(installed_version) || HAVE=""
if [ -z "$WANTED" ] || [ "$HAVE" != "$WANTED" ]; then
    echo "ERROR: $(basename "$PKG") is NOT installed: the cause is above." >&2
    echo "       The node has yuneta-agent ${HAVE:-none, or half installed}." >&2
    exit 1
fi
echo "[✓] Yuneta runtime installed."

# ----- Certbot (TLS for the bundled web server) -----------------------------
# Runtime/ops tool — installed on BOTH distros, regardless of --runtime-only,
# via the bundled distro-correct helper (snap on Debian, EPEL dnf on RHEL).
# Both families ship the helper as install-certbot.sh since 7.8.6; the -snap
# name is the pre-7.8.6 Debian one, kept for a node installing an older release.
CERTBOT_HELPER="/yuneta/bin/install-certbot.sh"
if [ ! -x "$CERTBOT_HELPER" ] && [ -x /yuneta/bin/install-certbot-snap.sh ]; then
    CERTBOT_HELPER="/yuneta/bin/install-certbot-snap.sh"
fi
echo "[i] Installing certbot..."
if [ -x "$CERTBOT_HELPER" ]; then
    if "$CERTBOT_HELPER"; then
        echo "[✓] certbot installed."
    else
        echo "[!] certbot install reported issues (see above)." >&2
    fi
else
    echo "[!] $CERTBOT_HELPER not found; skipping certbot." >&2
fi

# ----- Developer toolchain (default on; --runtime-only to skip) -------------
# Delegates to the bundled, distro-correct, resilient dev-deps helper so the
# package list has a single source of truth. This keeps everything in one run.
want_dev() {
    # No prompts, no stops: install the toolchain unless --runtime-only.
    if [ "$RUNTIME_ONLY" = "1" ]; then
        return 1
    fi
    return 0
}

if want_dev; then
    echo "[i] Installing developer toolchain..."
    if [ -x /yuneta/bin/install-yuneta-dev-deps.sh ]; then
        if /yuneta/bin/install-yuneta-dev-deps.sh; then
            echo "[✓] Developer toolchain installed."
        else
            echo "[!] Developer toolchain install reported issues (see above)." >&2
        fi
    else
        echo "[!] /yuneta/bin/install-yuneta-dev-deps.sh not found; skipping toolchain." >&2
    fi
else
    echo "[i] Skipped developer toolchain (pure runtime install)."
    echo "    Install it later: sudo /yuneta/bin/install-yuneta-dev-deps.sh"
fi

# ----- Verify the agent came up ---------------------------------------------
# The package's postinst starts the service through invoke-rc.d and ignores the
# result; on a systemd box the init script's output goes to the journal, so
# nothing about the start ever reaches this terminal. Without this check the
# run ends on a green tick whether or not anything is running. Ask the
# processes directly — the init script's own `status` exit code cannot be used,
# it reports the WEB server (absent on a fresh box), not the agent.
agent_running() {
    pat="$1"
    if command -v pgrep >/dev/null 2>&1; then
        pgrep -f "/agent/${pat}( |\$)" >/dev/null 2>&1
    else
        pidof -x "$pat" >/dev/null 2>&1
    fi
}

# --start forks and returns, so give the daemon a moment to appear.
AGENT_UP=0
tries=0
while [ "$tries" -lt 10 ]; do
    if agent_running yuneta_agent; then
        AGENT_UP=1
        break
    fi
    tries=$((tries + 1))
    sleep 1
done

# ----- The second agent, refreshed only once the first one is healthy -------
#
# An upgrade replaces both agent binaries on disk, and nothing restarts the
# SECOND one: the init script's stop_yunos() deliberately stops only the main
# agent (start brings up both, stop takes down one), and no package scriptlet
# touches yuneta_agent22 at all. "Do not bounce both at once" had become "never
# bounce the second one", so it kept running its old inode for as long as the
# node stayed up — five days on four nodes when this was found, and the code it
# was running was the version-comparison bug this very release fixes. The
# escape hatch was the oldest thing on the node, which is the exact opposite of
# what a second agent is for.
#
# The order is the whole point: the main agent must be up AND running the
# binary that was just installed before the spare is touched. If the main one
# is unhealthy, the spare is the only way in and it is left strictly alone.
running_on_stale_binary() {
    _p=$(pgrep -x "$1" 2>/dev/null | head -1)
    if [ -z "$_p" ]; then
        return 1
    fi
    readlink "/proc/$_p/exe" 2>/dev/null | grep -q ' (deleted)$'
}

# Run a command as the yuneta user (the agents refuse to run as root).
as_yuneta() {
    if command -v runuser >/dev/null 2>&1; then
        runuser -u yuneta -- "$@" >/dev/null 2>&1
    else
        su -s /bin/sh -c "$*" yuneta >/dev/null 2>&1
    fi
}

A22=/yuneta/agent/yuneta_agent22
A22_CFG=/yuneta/agent/yuneta_agent22.json
if running_on_stale_binary yuneta_agent22; then
    if [ "$AGENT_UP" != "1" ] || running_on_stale_binary yuneta_agent; then
        echo "[!] yuneta_agent22 is still running the previous binary, and it is NOT being" >&2
        echo "    restarted: yuneta_agent is not healthy, so the spare is the only agent" >&2
        echo "    left. Fix the main agent first, then: sudo $A22 --config-file=$A22_CFG --stop && --start" >&2
    elif [ -x "$A22" ] && [ -e "$A22_CFG" ]; then
        echo "[i] yuneta_agent is healthy on the new binary; refreshing yuneta_agent22…"
        as_yuneta "$A22" --config-file="$A22_CFG" --stop
        sleep 3
        as_yuneta "$A22" --config-file="$A22_CFG" --start
        sleep 3
        if agent_running yuneta_agent22 && ! running_on_stale_binary yuneta_agent22; then
            echo "[✓] yuneta_agent22 restarted on the installed binary."
        else
            echo "[!] yuneta_agent22 did NOT come back on the new binary. The node still has" >&2
            echo "    yuneta_agent, so it is reachable — but fix the spare:" >&2
            echo "    sudo $A22 --config-file=$A22_CFG --start" >&2
        fi
    fi
fi

AGENT22_UP=0
if agent_running yuneta_agent22; then
    AGENT22_UP=1
fi

echo ""
echo "    Re-login (or 'source /etc/profile.d/yuneta.sh') to pick up PATH."
echo "    Service: 'sudo service yuneta_agent status'"
echo ""
if [ "$AGENT_UP" = "1" ]; then
    if [ "$AGENT22_UP" = "1" ]; then
        echo "[✓] Done — yuneta_agent and yuneta_agent22 are running."
    else
        echo "[✓] Done — yuneta_agent is running (yuneta_agent22 is NOT)."
    fi
else
    echo "[!] Installed, but yuneta_agent is NOT running." >&2
    echo "    Start it:  sudo service yuneta_agent start" >&2
    echo "    Why not:   sudo journalctl -t yuneta_agent_init -n 50" >&2
    echo "               ls -lt /yuneta/realms/*/*/logs/" >&2
    exit 1
fi
