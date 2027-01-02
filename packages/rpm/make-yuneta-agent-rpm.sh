#!/usr/bin/env bash
#######################################################################
#               make-yuneta-agent-rpm.sh
#######################################################################
# Build an .rpm for Yuneta's Agent with systemd units (and a SysV script for
# other inits) (RHEL/Rocky/Alma).
#
# This is the RPM counterpart of ../make-yuneta-agent-deb.sh. It stages
# the SAME /yuneta runtime tree and the same generated helpers/configs,
# then packages it with rpmbuild instead of dpkg-deb. Differences are
# RHEL-specific:
#   - control file        -> RPM .spec (Requires/Recommends)
#   - postinst/prerm/postrm -> %post / %preun / %postun scriptlets
#   - adduser             -> useradd ; 'sudo' group -> 'wheel'
#   - locale-gen          -> glibc-langpack-* + /etc/locale.conf
#   - update-rc.d         -> chkconfig
#   - certbot via snap    -> certbot via EPEL (install-certbot.sh)
#   - dev deps via apt    -> dev deps via dnf (install-yuneta-dev-deps.sh)
#   - ships kernel.io_uring_disabled=0 (RHEL 9 disables io_uring; Yuneta's
#     yev_loop needs it) in /etc/sysctl.d/99-yuneta-core.conf
#
# Usage:
#     ./make-yuneta-agent-rpm.sh <project> <version> <release> <arch>
#
# Layout (relative to this script, which must live in yunetas/packages/rpm/):
#   - stages under: ./build/rpm/<arch>/stage/
#   - rpmbuild dir: ./build/rpm/<arch>/rpmbuild/
#   - outputs to:   ./dist/<project>-<version>-<release>.<dist>.<arch>.rpm
#
# Notes:
#   - All yunetas binaries must be pre-built (`yunetas build`).
#   - Builds only package whatever is in /yuneta/bin and /yuneta/agent —
#     the <arch> argument is a label (same contract as the .deb script);
#     for a real cross-arch package those dirs must hold cross-built bins.
#   - The .rpm is NOT installed by this script. Inspect with
#     `rpm -qlp`, `rpm -qp --scripts`, `rpmlint`.
#######################################################################

set -euo pipefail
umask 022

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd -P)"

if [ "${1:-}" = "--help" ] || [ "$#" -lt 4 ]; then
    echo "Usage: $0 <project> <version> <release> <arch>"
    exit 1
fi

PROJECT="$1"; shift
RAW_VERSION="$1"; shift
RELEASE="$1"; shift
ARCHITECTURE="$1"; shift

# RPM Version must not contain '-': map it to '~' (pre-release ordering).
VERSION="${RAW_VERSION//-/\~}"

BIN_DIR="/yuneta/bin"
BASE_DEST="${SCRIPT_DIR}/build/rpm/${ARCHITECTURE}"
STAGE="${BASE_DEST}/stage"
RPMTOP="${BASE_DEST}/rpmbuild"
SPEC="${BASE_DEST}/yuneta-agent.spec"
OUT_DIR="${SCRIPT_DIR}/dist"

echo "[i] Building RPM stage tree at: ${STAGE}"

#-----------------------------------------------------#
#   Resolve YUNETAS_BASE
#-----------------------------------------------------#
if [[ -n "${YUNETAS_BASE:-}" && ! -d "$YUNETAS_BASE" ]]; then
    echo "Warning: YUNETAS_BASE='$YUNETAS_BASE' is not a directory. Falling back..." >&2
    unset YUNETAS_BASE
fi
if [[ -z "${YUNETAS_BASE:-}" ]]; then
    if [[ -d "/yuneta/development/yunetas" ]]; then
        YUNETAS_BASE="/yuneta/development/yunetas"
    fi
fi
if [[ -z "${YUNETAS_BASE:-}" ]]; then
    echo "Error: Could not determine YUNETAS_BASE. Set the env var or ensure /yuneta/development/yunetas exists." >&2
    exit 1
fi
echo "Using YUNETAS_BASE: $YUNETAS_BASE"

#-----------------------------------------------------#
#   Fresh stage tree (mirror of the .deb layout, no DEBIAN/)
#-----------------------------------------------------#
rm -rf "${BASE_DEST}"
mkdir -p "${STAGE}/etc/profile.d"
mkdir -p "${STAGE}/etc/sudoers.d"
mkdir -p "${STAGE}/etc/init.d"
mkdir -p "${STAGE}/etc/letsencrypt/renewal-hooks/deploy"
mkdir -p "${STAGE}/yuneta/agent/service"
mkdir -p "${STAGE}/yuneta/agent"
mkdir -p "${STAGE}/yuneta/bin"
mkdir -p "${STAGE}/yuneta/gui"
mkdir -p "${STAGE}/yuneta/realms"
mkdir -p "${STAGE}/yuneta/repos"
mkdir -p "${STAGE}/yuneta/store/certs/private"
mkdir -p "${STAGE}/yuneta/store/queues/gate_msgs2"
mkdir -p "${STAGE}/yuneta/share"
mkdir -p "${STAGE}/yuneta/development/yunetas/outputs"
mkdir -p "${STAGE}/yuneta/development/yunetas/outputs_ext"
mkdir -p "${STAGE}/yuneta/development/yunetas/tools/cmake"
mkdir -p "${STAGE}/yuneta/development/projects"
mkdir -p "${STAGE}/etc/yuneta"
mkdir -p "${STAGE}/var/crash"
mkdir -p "${STAGE}/etc/sysctl.d"
mkdir -p "${STAGE}/etc/security/limits.d"
mkdir -p "${STAGE}/etc/logrotate.d"
mkdir -p "${STAGE}/etc/fail2ban/filter.d"
mkdir -p "${STAGE}/etc/fail2ban/jail.d"

# --- Single-file utilities into /yuneta/bin ---
BINARIES=(
    keycloak_pkey_to_jwks
    list_queue_msgs2
    tr2check
    tr2keys
    tr2list
    tr2migrate
    tr2restore
    watchfs
    ybatch
    ycli
    ycommand
    ylist
    yshutdown
    ystats
    ytests

    fs_watcher
    inotify
    yclone-gclass
    yclone-project
    ymake-skeleton
    yscapec
    ytestconfig
    yuno-skeleton
)
for BINARY in "${BINARIES[@]}"; do
    SRC="${BIN_DIR%/}/${BINARY}"
    if [ ! -x "${SRC}" ]; then
        echo "[-] Missing or non-executable binary: ${SRC}" >&2
        exit 2
    fi
    install -D -m 0755 "${SRC}" "${STAGE}/yuneta/bin/${BINARY}"
done

# --- Copy bundled trees (if present), dereferencing symlinks ---
copy_tree() {
    local src="$1" dst_base="$2"
    if [ -d "$src" ]; then
        echo "[i] Copying $(basename "$src") -> ${dst_base}"
        cp -a --dereference "$src" "$dst_base"/
    else
        echo "[!] Skipping missing dir: $src"
    fi
}

#
#   The web servers WITHOUT what running them left behind: the *_temp
#   directories (nginx's, owned by its worker user and 0700, so a copy by
#   anyone else dies on them: it did twice, building on an Orange Pi), the
#   logs (the build machine's own, hundreds of MB, that were copied only to
#   be deleted) and pid files.  The logs directory itself stays, empty:
#   nginx opens its error log there before it reads the conf.  The *_temp
#   ones nginx creates when it starts.
#
copy_webserver_tree() {
    local src="$1" dst_base="$2"
    if [ -d "$src" ]; then
        echo "[i] Copying $(basename "$src") -> ${dst_base} (without *_temp, logs, pids)"
        tar -C "$(dirname "$src")" --dereference \
            --exclude='*_temp' --exclude='*/logs/*' --exclude='*.pid' \
            -cf - "$(basename "$src")" | tar -C "$dst_base" -xpf -
        local rc=("${PIPESTATUS[@]}")   # Read at once: the next command resets it
        if [ "${rc[0]}" -ne 0 ] || [ "${rc[1]}" -ne 0 ]; then
            echo "[-] Cannot copy $src" >&2
            exit 2
        fi
    else
        echo "[!] Skipping missing dir: $src"
    fi
}

copy_tree "/yuneta/bin/ncurses"                 "${STAGE}/yuneta/bin"
copy_webserver_tree "/yuneta/bin/nginx"         "${STAGE}/yuneta/bin"
copy_tree "/yuneta/bin/skeletons"               "${STAGE}/yuneta/bin"
# Sparse SDK tree: same YUNETAS_BASE path as a full source checkout, so
# outputs/ lives at /yuneta/development/yunetas/outputs on EVERY node.
copy_tree "${YUNETAS_BASE}/outputs_ext"         "${STAGE}/yuneta/development/yunetas"
copy_tree "${YUNETAS_BASE}/outputs"             "${STAGE}/yuneta/development/yunetas"
copy_tree "${YUNETAS_BASE}/tools"               "${STAGE}/yuneta/development/yunetas"

#
#   The glibc stamp must ship: it is what stops a node from compiling its own
#   yunos against these archives under a different glibc, which links cleanly
#   and then corrupts the heap at run time. Written by the gobj-c build (see
#   tools/cmake/libc_guard.cmake); missing means the payload was not built
#   from a current SDK.
#
STAMP="${STAGE}/yuneta/development/yunetas/outputs/lib/yuneta_libc.stamp"
if [ ! -s "${STAMP}" ]; then
    echo "[-] Missing glibc stamp: ${STAMP}" >&2
    echo "    Rebuild the SDK (yunetas clean && yunetas build) before packaging." >&2
    exit 2
fi
echo "[i] Payload archives built against glibc $(cat "${STAMP}")"
install -D -m 0644 "${YUNETAS_BASE}/.config"    "${STAGE}/yuneta/development/yunetas/.config"

#
#   The licenses: Yuneta's (LICENSE.txt) and those of the code of others the
#   package carries (THIRD-PARTY-NOTICES: the external libraries in the static
#   binaries and outputs_ext/, nginx, glibc). Beside the SDK they
#   cover, and as %license files in /usr/share/licenses/<package>/.
#
for _notice in LICENSE.txt THIRD-PARTY-NOTICES; do
    if [ ! -s "${YUNETAS_BASE}/${_notice}" ]; then
        echo "[-] Missing ${YUNETAS_BASE}/${_notice}: the package must carry the licenses" >&2
        exit 2
    fi
    install -D -m 0644 "${YUNETAS_BASE}/${_notice}" "${STAGE}/yuneta/development/yunetas/${_notice}"
    install -D -m 0644 "${YUNETAS_BASE}/${_notice}" "${STAGE}/usr/share/licenses/${PROJECT}/${_notice}"
done

# Strip the lab programs from the payload: the load generators (stress_*)
# have no place on a production node, and the benchmarks (perf_*, and
# static_binary_test) have a package of their own, yuneta-perf
# (packages/make-yuneta-perf.sh). Up to 7.37.1 they went in this one, 470 MB
# of the disk of each node.
rm -f "${STAGE}"/yuneta/development/yunetas/outputs/yunos/stress_* \
      "${STAGE}"/yuneta/development/yunetas/outputs/bin/stress_* \
      "${STAGE}"/yuneta/development/yunetas/outputs/bin/perf_* \
      "${STAGE}"/yuneta/development/yunetas/outputs/bin/static_binary_test

#
#   The web server configuration belongs to the NODE, not to the builder.
#
#   copy_webserver_tree stages /yuneta/bin/nginx whole but for its runtime
#   state, so without this the package carried the BUILD machine's
#   nginx.conf and conf.d/ vhosts, and
#   %files lists /yuneta as a directory — tagging a file inside it
#   %config(noreplace) is not even possible (rpmbuild: "file listed
#   twice"). Stripping them from the payload is what makes an overwrite
#   impossible: a file the package does not contain cannot be replaced.
#   The pristine nginx.conf.default stays, and %post seeds from it.
#
#   The rest of conf/ belongs to the node as well, and on a machine that
#   serves something it holds more than nginx.conf: copies of it
#   (nginx.conf.bak, an operator's nginx.conf.<name>, the nginx.conf.pkgsave
#   of the last upgrade), and files of its own that nginx.conf includes. Up
#   to 7.32.6 they all went into the package. A nginx.conf.pkgsave in the
#   payload is worse than a leak: on a node with no nginx.conf, %posttrans
#   restores it instead of seeding nginx.conf.default. So conf/ keeps only
#   what the nginx build installs there: each *.default, the file of each
#   *.default but nginx.conf, and the charset maps. And sbin/ loses the
#   nginx.old that nginx's `make install` keeps.
#
_conf="${STAGE}/yuneta/bin/nginx/conf"
if [ -d "${_conf}" ]; then
    rm -f "${_conf}/nginx.conf"
    rm -rf "${_conf}/conf.d"
    _stripped=0
    for _f in "${_conf}"/* "${_conf}"/.[!.]*; do
        if [ ! -e "${_f}" ] && [ ! -L "${_f}" ]; then
            continue
        fi
        _name="$(basename "${_f}")"
        case "${_name}" in
            *.default|koi-utf|koi-win|win-utf)
                continue
                ;;
        esac
        if [ -f "${_f}" ] && [ ! -L "${_f}" ] && [ -f "${_f}.default" ]; then
            continue
        fi
        rm -rf "${_f}"
        _stripped=$((_stripped+1))
    done
    mkdir -p "${_conf}/conf.d"
    rm -f "${STAGE}/yuneta/bin/nginx/sbin/"*.old
    echo "[i] Stripped node-owned web config from nginx (nginx.conf, conf.d/, ${_stripped} other entries of conf/)"
fi

#
#   outputs/ keeps only what the SDK installed there.
#
#   outputs/ is one tree for the SDK and for every project of the machine: a
#   project installs its yunos into outputs/yunos and its translations into
#   outputs/share. The riscv64 packages of 7.32.0 to 7.32.5, made on a node,
#   carried the yunos of a closed project. 7.32.7 took out the files of the
#   projects registered in ~/.yuneta/projects.json, and the 7.32.7 package of
#   a deploy center still carried the yunos of a project built there and never
#   registered. A list of what to take out misses what nobody listed, so this
#   is a list of what to keep:
#     - each file that the install_manifest.txt of a module of the SDK names
#       under outputs/ (the `make install` of the module writes it),
#     - include/yuneta_version.h and include/yuneta_config.h, written by
#       `yunetas init` and `yunetas build`,
#     - lib/yuneta_libc.stamp, written by the cmake of gobj-c,
#     - lib/yuneta_sdk_commit.stamp, written by the install of each library.
#   Any other file of outputs/ goes, and each directory that it leaves empty.
#   A module with no build/ was not built on this machine, so it has nothing
#   in outputs/. A module with a build/ and no install_manifest.txt stops the
#   build: it is not installed, and its files are on no list. A
#   clean build machine has nothing else in outputs/, so nothing goes.
#
keep_sdk_outputs() {
    local stage_out="$1/outputs"
    local -A keep=()
    local dir manifest f rel d
    local n=0
    for dir in "${YUNETAS_BASE}"/{kernel,modules,utils,yunos,stress,performance}/c/*/; do
        if [ ! -f "${dir}CMakeLists.txt" ] || [ ! -d "${dir}build" ]; then
            continue
        fi
        manifest="${dir}build/install_manifest.txt"
        if [ ! -f "${manifest}" ]; then
            echo "[-] ${dir} is built but not installed (no ${manifest})." >&2
            echo "    Run 'yunetas build' before packaging." >&2
            exit 2
        fi
        # || [ -n ]: CMake writes the manifest with no newline after its last line
        while IFS= read -r f || [ -n "${f}" ]; do
            case "${f}" in
                "${YUNETAS_BASE}/outputs/"*)
                    keep["${f#"${YUNETAS_BASE}/outputs/"}"]=1
                    ;;
            esac
        done < "${manifest}"
    done
    keep["include/yuneta_version.h"]=1
    keep["include/yuneta_config.h"]=1
    keep["lib/yuneta_libc.stamp"]=1
    keep["lib/yuneta_sdk_commit.stamp"]=1

    while IFS= read -r -d '' f; do
        rel="${f#"${stage_out}/"}"
        if [ -n "${keep["${rel}"]+x}" ]; then
            continue
        fi
        rm -f "${f}"
        n=$((n+1))
        echo "    - outputs/${rel}"
        d="$(dirname "${f}")"
        while [ "${d}" != "${stage_out}" ] && rmdir "${d}" 2>/dev/null; do
            d="$(dirname "${d}")"
        done
    done < <(find "${stage_out}" \( -type f -o -type l \) -print0)
    echo "[i] Took out of outputs/ ${n} file(s) that the SDK did not install"
}
keep_sdk_outputs "${STAGE}/yuneta/development/yunetas"

# The caches that running the python tools of tools/ leaves on the build
# machine: bytecode of its python, of no use on another node.
if [ -d "${STAGE}/yuneta/development/yunetas/tools" ]; then
    find "${STAGE}/yuneta/development/yunetas/tools" -name __pycache__ -type d -prune -exec rm -rf {} +
fi

# --- Optional: bundle SSH public key(s) for user 'yuneta' ---
YUNETA_AUTH_KEYS_FILE="${YUNETA_AUTHORIZED_KEYS:-${SCRIPT_DIR}/authorized_keys/authorized_keys}"
BUNDLED_AUTH_KEYS=0
if [ -f "${YUNETA_AUTH_KEYS_FILE}" ]; then
    echo "[i] Bundling authorized_keys from ${YUNETA_AUTH_KEYS_FILE}"
    install -D -m 0644 "${YUNETA_AUTH_KEYS_FILE}" "${STAGE}/etc/yuneta/authorized_keys"
    BUNDLED_AUTH_KEYS=1
fi

# --- Copy yuneta_agent binaries (required) and config samples ---
AGENT_SRC_1="/yuneta/agent/yuneta_agent"
AGENT_SRC_2="/yuneta/agent/yuneta_agent22"
AGENT_SRC_4="/yuneta/agent/yuneta_agent44"
AGENT_JSON_1="${YUNETAS_BASE}/packages/templates/yuneta_agent.json.sample"
AGENT_JSON_2="${YUNETAS_BASE}/packages/templates/yuneta_agent22.json.sample"

for f in "${AGENT_SRC_1}" "${AGENT_SRC_2}" "${AGENT_SRC_4}"; do
    if [ ! -x "${f}" ]; then
        echo "[-] Missing or non-executable: ${f}" >&2
        exit 2
    fi
done

install -D -m 0755 "${AGENT_SRC_1}" "${STAGE}/yuneta/agent/yuneta_agent"
install -D -m 0755 "${AGENT_SRC_2}" "${STAGE}/yuneta/agent/yuneta_agent22"
install -D -m 0755 "${AGENT_SRC_4}" "${STAGE}/yuneta/agent/yuneta_agent44"
install -D -m 0644 "${AGENT_JSON_1}" "${STAGE}/yuneta/agent/yuneta_agent.json.sample"
install -D -m 0644 "${AGENT_JSON_2}" "${STAGE}/yuneta/agent/yuneta_agent22.json.sample"

# --- The agent's certs: the controlcenter's certificate, nothing else ---
# The agent's own pair (yuneta_agent.{crt,key}) is made ON the node by
# yuneta-agent-cert (postinst, the unit's ExecStartPre): up to 7.30.5 the
# build machine's /yuneta/agent/certs went in, the same key on every node.
install -D -m 0644 "${YUNETAS_BASE}/yunos/c/yuno_agent/certs/controlcenter.crt" \
    "${STAGE}/yuneta/agent/certs/controlcenter.crt"

#-----------------------------------------------------#
#   Generated runtime files (verbatim from the .deb)
#-----------------------------------------------------#

# --- Certs validator ---
cat > "${STAGE}/yuneta/bin/check-certs-validity.sh" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# check-certs-validity.sh
# Recursively list *.crt and show subject, dates, and expiry status.
#######################################################################
set -euo pipefail

OPENSSL="$(command -v openssl || true)"
if [ -z "${OPENSSL}" ]; then
    echo "openssl not found in PATH" >&2
    exit 127
fi

if [ "$#" -eq 0 ]; then
    set -- "."
fi

process_file() {
    file="$1"
    echo "==============> ${file}"
    if ! "${OPENSSL}" x509 -noout -in "${file}" -subject -dates 2>/dev/null; then
        echo "not a valid X.509 certificate" >&2
        return 0
    fi
    if "${OPENSSL}" x509 -in "${file}" -noout -checkend 0 >/dev/null 2>&1; then
        echo "status: valid (not expired)"
    else
        echo "status: EXPIRED"
    fi
}

for path in "$@"; do
    if [ -d "${path}" ]; then
        find "${path}" -type f -name '*.crt' -print0 | \
        while IFS= read -r -d '' crt; do
            process_file "${crt}"
        done
    elif [ -f "${path}" ]; then
        process_file "${path}"
    else
        echo "skip: path not found: ${path}" >&2
    fi
done
EOF
chmod 0755 "${STAGE}/yuneta/bin/check-certs-validity.sh"

# --- Profile snippet (env, limits for shells, aliases) ---
cat > "${STAGE}/etc/profile.d/yuneta.sh" <<'EOF'
#!/bin/sh
# Yuneta environment
export YUNETA_DIR=/yuneta
export PATH="/yuneta/bin:/usr/sbin:/sbin:/home/yuneta/.local/bin:$PATH"

ulimit -c unlimited 2>/dev/null || true
# Open files: raise the soft limit to the hard one, which pam_limits sets to
# fs.nr_open (4000000). A shell cannot raise its hard limit, and Linux refuses
# "unlimited" for open files. systemd starts a desktop terminal with a soft
# limit of 1024, whatever the hard is.
ulimit -Sn "$(ulimit -Hn)" 2>/dev/null || true
# Needed by any yuno started from a shell, ycommand included: its yev_loop
# pins io_uring ring memory against RLIMIT_MEMLOCK.
ulimit -l unlimited 2>/dev/null || true

# /yuneta/development/yunetas is the single SDK base on every node: full
# source checkout on dev nodes, sparse SDK (outputs/, outputs_ext/, tools/,
# .config — no sources) staged by this package on runtime nodes.
alias y='cd /yuneta/development/yunetas'
alias salidas='cd /yuneta/development/yunetas/outputs'
alias outputs='cd /yuneta/development/yunetas/outputs'
export PATH="/yuneta/development/yunetas/outputs/yunos:/yuneta/development/yunetas/tools/agent:$PATH"

alias logs='cd /yuneta/realms/agent/logcenter/logs'
alias ll='ls -la'

EOF
chmod 0644 "${STAGE}/etc/profile.d/yuneta.sh"

# --- Core dump directory ownership, re-asserted at every boot ---
#
# /var/crash is NOT ours alone: on RHEL/Rocky kexec-tools (kdump) also owns it,
# declared root:root 0755. A one-shot chmod/chown in %post therefore holds only
# until the next transaction that touches kexec-tools, which silently reverts
# the group and mode — and then cores stop being written with no diagnostic at
# all. systemd-tmpfiles re-applies this on every boot, so the setting survives.
mkdir -p "${STAGE}/usr/lib/tmpfiles.d"
cat > "${STAGE}/usr/lib/tmpfiles.d/yuneta-crash.conf" <<'EOF'
# Yuneta: core dumps land in /var/crash (see kernel.core_pattern in
# /etc/sysctl.d/99-yuneta-core.conf). The directory is shared with kdump, whose
# package resets it to root:root 0755, so re-assert group write for 'yuneta'
# here — it is applied at boot and by `systemd-tmpfiles --create`.
d /var/crash 0775 root yuneta -
EOF
chmod 0644 "${STAGE}/usr/lib/tmpfiles.d/yuneta-crash.conf"

# --- Kernel tuning + core dumps + io_uring (RHEL needs it ON) ---
cat > "${STAGE}/etc/sysctl.d/99-yuneta-core.conf" <<'EOF'
# Yuneta: TCP server tuning
# yuneta: write core files to /var/crash
# Install this file in /etc/sysctl.d/ and execute `sudo sysctl --system`
#

net.core.somaxconn = 65535

kernel.core_uses_pid = 0
kernel.core_pattern = /var/crash/core.%e

fs.file-max = 4000000
fs.nr_open  = 4000000

# Each tranger2 rt_disk follower (a non-master reader of a topic) uses one
# inotify instance; the 128 default is too low for a node running many yunos.
fs.inotify.max_user_instances = 4096
fs.inotify.max_user_watches = 524288

# Defensive cushion above the 16384 kernel default: on IN_Q_OVERFLOW fs_watcher
# aborts the yuno (ydaemon relaunches it with a clean reload), so a bigger
# per-instance queue makes that bounce less likely under CREATE/DELETE bursts.
fs.inotify.max_queued_events = 65536

# Yuneta's event loop (yev_loop) is io_uring-based. RHEL/Rocky/Alma 9 ship
# kernel.io_uring_disabled=2 (fully disabled, a hardening default), which
# makes every yuno abort at startup. Re-enable it for all processes.
kernel.io_uring_disabled = 0

EOF
chmod 0644 "${STAGE}/etc/sysctl.d/99-yuneta-core.conf"

# --- limits drop-in ---
cat > "${STAGE}/etc/security/limits.d/99-yuneta-core.conf" <<'EOF'
# Yuneta: file limits tuning
# Install this file in /etc/security/limits.d
# pam_limits.so is enabled by default in RHEL's /etc/pam.d/system-auth

yuneta  soft    core    unlimited
yuneta  hard    core    unlimited
yuneta  soft    nofile  unlimited
yuneta  hard    nofile  unlimited

# memlock: io_uring rings are pinned memory charged against RLIMIT_MEMLOCK,
# and the budget is per USER, shared by every yuno running as yuneta.
# A yuno with io_uring_entries=32768 pins ~3.2 MB (SQEs 32768*64 + CQEs
# 65536*16 + SQ array), so the usual 8 MB default only admits two of them:
# the third yuno onwards dies at startup with ENOMEM in yev_loop_create(),
# and the ydaemon watcher relaunches it forever. Seen on a fresh node with
# 7 GB of free RAM — it is a limit, never a shortage of memory.
yuneta  soft    memlock unlimited
yuneta  hard    memlock unlimited
EOF
chmod 0644 "${STAGE}/etc/security/limits.d/99-yuneta-core.conf"

# --- logrotate drop-in for the web server of the node ---
#
# nginx has no rotation of its own: it only knows how to reopen its files when
# it gets USR1. Without this file access.log and error.log grow for the life of
# the node. Measured on the five nodes on 2026-08-05, not one log had ever been
# rotated; the busiest was writing 3.5 MB a day. Nobody noticed, because the
# failure is not an outage -- it is a file that becomes too big to read.
cat > "${STAGE}/etc/logrotate.d/yuneta" <<'EOF'
#
#   Yuneta: rotation for the logs of the node's web server.
#
#   nginx has no rotation of its own. It only knows how to reopen its files
#   when it gets USR1, so without this drop-in access.log and error.log grow
#   for the life of the node.
#
#   missingok covers a node where nginx is not installed.
#
#   The yunos do NOT rotate here. Each one writes numbered files under
#   /yuneta/realms/<realm>/<yuno>/logs/ and rotates them itself.
#
/yuneta/bin/nginx/logs/*.log
{
    daily
    rotate 30
    missingok
    notifempty
    compress

    #   Rotate to '<name>.1', never to '<name>-YYYYMMDD'.
    #
    #   NOT decoration: /etc/logrotate.conf on RHEL and Rocky carries a global
    #   'dateext', and without this the same drop-in gives 'access.log.1' on
    #   Debian and 'access.log-20260808' on Rocky. The webstats yuno reads
    #   '<path>' and '<path>.1' -- the day it reports is the day the LINE
    #   carries, and the previous day lives in the '.1' that delaycompress
    #   leaves uncompressed. With dateext there is no '.1', so that yuno reads
    #   today's file alone and reports the previous day as empty, with nothing
    #   in any log to say why. Measured on a Rocky 9 test node, 2026-08-09.
    nodateext

    #   The master keeps writing to the renamed file until it gets the signal
    #   below, so the most recent rotation is compressed one day later. To
    #   compress it immediately would cut the lines still in flight.
    delaycompress

    #   One postrotate for the whole set, not one for each file.
    sharedscripts

    #   Take mode and ownership from the file that is rotated: they are not
    #   the same on all nodes (yuneta-web on most, yuneta or root on others).
    #
    #   Do not be surprised if the owner changes on the first rotation. The
    #   file logrotate creates here inherits the old owner, and then nginx
    #   reopens it and gives it to the `user` of its own config, so that the
    #   workers can write. Measured: logrotate leaves root:root, and after
    #   the USR1 the file is yuneta:root. That is nginx doing its job, not a
    #   rotation that went wrong.
    create

    postrotate
        pidfile=/yuneta/bin/nginx/logs/nginx.pid
        if [ -s "$pidfile" ]; then
            #
            #   The directory is of yuneta-web, which whoever takes nginx
            #   can use: root follows no link here, waits for no fifo, and
            #   takes nothing but a number (7.47.0).
            #
            pid=$(dd if="$pidfile" iflag=nofollow,nonblock bs=20 count=1 2>/dev/null | head -n 1)
            case "$pid" in
                ""|*[!0-9]*)
                    pid="0"
                    ;;
            esac
            #
            #   Signal only a master that is really alive, and really
            #   nginx. A pid file outlives a server that was stopped,
            #   and USR1 sent to a pid the kernel gave to somebody else
            #   hits a process that has nothing to do with us.
            #
            #   Asked through /proc, NOT with `kill -0`. On RHEL/Rocky,
            #   inside logrotate's SELinux domain (logrotate_t), `kill
            #   -0` on the master answers "Permission denied" while
            #   `kill -USR1` goes through. The old guard,
            #   `if kill -0 ... 2>/dev/null`, therefore skipped the
            #   signal EVERY night without a word, and nginx went on
            #   writing to the rotated file until its next restart.
            #   Measured on a Rocky 9 test node, 2026-09-12.
            #
            #   /proc/<pid>/comm is the name of the EXECUTABLE, `nginx`.
            #   What `ps` shows ("nginx: master process") is the command
            #   line the master rewrites, and comm does not follow it.
            #
            case "$(cat /proc/"$pid"/comm 2>/dev/null)" in
                nginx)
                    kill -USR1 "$pid"
                    ;;
                *)
                    echo "yuneta logrotate: $pidfile names no live nginx master ($pid), logs not reopened" >&2
                    ;;
            esac
        fi
    endscript
}

#
#   The logs of the certbot deploy hook and of copy-certs.sh. They are small,
#   but they are append-only for the life of the node too.
#
/var/log/yuneta/*.log
{
    monthly
    rotate 12
    missingok
    notifempty
    compress
    delaycompress
    create 0644 root root
}
EOF
chmod 0644 "${STAGE}/etc/logrotate.d/yuneta"

# --- fail2ban: filter and jail for the web server of the node ---
#
# The stock nginx-botsearch filter looks for webmail, phpMyAdmin, WordPress and
# cgi-bin. Measured against 15 days of a real node's access.log it matched 1089
# lines out of 224645, while that log held 95829 refused requests. What arrives
# is .env, .git/config and a long tail of invented .php names, so the node was
# being scanned all day with nothing watching.
cat > "${STAGE}/etc/fail2ban/filter.d/yuneta-nginx-probe.conf" <<'EOF'
# Fail2Ban filter: requests that can only be a probe on a Yuneta node.
#
# The signal is not "a 404". Search engines collect 404s all day on pages that
# moved, and banning them would be worse than the probing. The signal is WHAT
# was asked for:
#
#   - Any .php path. A Yuneta node runs no PHP anywhere: no interpreter, no
#     handler, no proxy to one. A request for a .php file cannot be a mistake.
#   - Dot-directories that hold source control or credentials: .env, .git,
#     .aws, .ssh, .svn, .hg. Nothing serves these on purpose.
#   - The WordPress surface, /wp-*. No node runs WordPress either.
#   - /cgi-bin. No node serves CGI, and what asks for it does not want a
#     script: the requests are path traversal reaching for /bin/sh, written
#     as /cgi-bin/.%2e/.%2e/.../bin/sh and as the double-encoded
#     /cgi-bin/%%32%65%%32%65/.../bin/sh.
#
# The status is NOT looked at, and that took a fresh node to learn. The first
# version of this filter matched only 404, 403 and 444, on the reasoning that a
# path some app really serves would stop matching the moment it answered 200.
# That reasoning holds for a static site and collapses on a SPA: with
# `try_files $uri $uri/ /index.html` every unknown path answers 200 with
# index.html, so /wp-login.php came back 200 and the filter never fired. On a
# node that also serves static sites the same restriction hid 606 more lines
# in one day -- probes answered 301 by the http->https redirect, and probes
# answered 200 by a SPA.
#
# Dropping the status costs nothing here because the paths cannot be
# legitimate: no Yuneta node runs PHP or WordPress, and nothing serves .env or
# .git. Verified on a day of real traffic -- of the lines the status
# restriction used to hide, none came from another node of the fleet and none
# from a real crawler.
#
# Do not soften this into "ban on N 404s". Measured on the same log, that would
# have banned Googlebot, Bingbot and Applebot, which collect 404s honestly.
#
# The path is matched up to the query string ([^"?]*), so a `.php` appearing
# only in a parameter is not a match.
#
# It is worth knowing who this catches. Of the lines it matches, several
# hundred carry the user agent of Googlebot, GPTBot or ClaudeBot -- and every
# one of them is an impostor: the addresses reverse to googleusercontent.com
# and to Cloudflare, not to googlebot.com or to OpenAI, and the real Googlebot
# does not ask for /.env.backup. Banning them is the point, not a side effect:
# the crawler name is being worn to walk past allowlists that only read it.

[INCLUDES]

before = common.conf

[Definition]

_method = (?:GET|POST|HEAD|PUT|PATCH|DELETE|OPTIONS|PROPFIND)
_path   = [^"?]*

failregex = ^<HOST> \- \S+ \[\] "%(_method)s %(_path)s\.php[^"]*" \d+ .*$
            ^<HOST> \- \S+ \[\] "%(_method)s %(_path)s/\.(?:env|git|aws|ssh|svn|hg)[^"]*" \d+ .*$
            ^<HOST> \- \S+ \[\] "%(_method)s %(_path)s/wp-[^"]*" \d+ .*$
            ^<HOST> \- \S+ \[\] "%(_method)s %(_path)s/cgi-bin[^"]*" \d+ .*$

ignoreregex =

datepattern = {^LN-BEG}%%ExY(?P<_sep>[-/.])%%m(?P=_sep)%%d[T ]%%H:%%M:%%S(?:[.,]%%f)?(?:\s*%%z)?
              ^[^\[]*\[({DATE})
              {^LN-BEG}
EOF
chmod 0644 "${STAGE}/etc/fail2ban/filter.d/yuneta-nginx-probe.conf"

cat > "${STAGE}/etc/fail2ban/jail.d/yuneta-nginx.conf" <<'EOF'
#
#   Yuneta: watch the web server of the node for probes.
#
#   logpath is written as globs so a node that installs only one of the two
#   web servers is not an error: an unmatched glob is skipped, while a literal
#   path that does not exist is fatal.
#
#   ON A NODE WITH SELINUX ENFORCING THE GLOBS DO NOT WORK, and they fail in
#   the least helpful way available. fail2ban_t cannot list /yuneta/bin, which
#   is default_t, and that particular denial is dontaudited -- it writes no
#   AVC. The globs expand to nothing, fail2ban calls it a fatal
#   misconfiguration and the server exits 255, and not one line of the error
#   names SELinux. Seen on Rocky 9. There, override logpath per node with a
#   LITERAL path, which never lists a directory, and label the log directory
#   so the file can be opened:
#
#       semanage fcontext -a -t var_log_t "/yuneta/bin/nginx/logs(/.*)?"
#       restorecon -R /yuneta/bin/nginx/logs
#
#   Put the override in the same zz- file that enables the jails.
#
#   The globs deliberately do NOT end in a wildcard. access.log* would also
#   match the rotated access.log.1, and every restart of fail2ban would read
#   the whole of yesterday again and ban addresses that stopped days ago.
#
#   banaction is not set on purpose: the distribution decides. Debian resolves
#   it to nftables or iptables, and RHEL to firewalld, and each of those is
#   already configured on its own node.
#
#   BOTH JAILS ARE DISABLED IN THIS FILE, and that is not timidity. If NONE of the logpath
#   globs of a jail resolves to a file, fail2ban does not skip the jail: it
#   refuses to configure and the whole server exits 255, taking every OTHER
#   jail down with it -- sshd included. A node that has this package but has
#   not started its web server yet is exactly that case, so an enabled-by
#   -default jail would turn a fresh install into a node with no fail2ban at
#   all, quietly.
#
#   The package turns them on in another file, zz-yuneta-nginx-enabled.conf,
#   once it knows that fail2ban loads them (7.43.0+). By hand, and to see that
#   the bans reach the firewall:
#
#       sudo /usr/libexec/yuneta/yuneta-fail2ban setup
#       sudo /usr/libexec/yuneta/yuneta-fail2ban check
#
#   To have none of it on this node: sudo touch /etc/yuneta/no-fail2ban-setup
#
#   A separate file on purpose: this one is a conffile, and a node that edits
#   it earns a prompt on every upgrade. jail.d is read in alphabetical order,
#   so a zz- name is the last word.
#
[DEFAULT]
#   The nodes call each other -- the openidc discovery of the web server, the
#   agents, the deploy tools. None of that asks for a .php, so no ban has ever
#   been owed to a peer, but a jail that can lock the fleet out of itself is
#   not worth the risk it removes.
ignoreip = 127.0.0.1/8 ::1

[yuneta-nginx-probe]
enabled  = false
port     = http,https
filter   = yuneta-nginx-probe
#   backend is set here and not left to the node. A node whose [DEFAULT]
#   says `backend = systemd` -- artgins does, in its own
#   jail.d/defaults-debian.conf -- makes every jail read the journal and
#   ignore logpath, and the jail then runs forever watching nothing while
#   `fail2ban-client status` reports it healthy. The only tell is
#   `get <jail> logpath` answering "No file is currently monitored".
backend  = auto
logpath  = /yuneta/bin/*/logs/access.log
           /yuneta/bin/*/nginx/logs/access.log
#   WHAT THIS JAIL CANNOT TELL: who made the client ask. A page or an email
#   of a third party that a user of this node opens can carry three
#   <img src="https://this-node/x.php">, and the user's browser asks for
#   them from the user's address: the jail bans a legitimate client for a
#   day, and with it everybody behind the same address (an office). Nothing
#   in the access.log tells that request from a scanner's. The Referer and
#   the User-Agent are the sender's to choose, and an exemption that a
#   browser can earn, a scanner can earn too. So the filter stays as it is
#   and the remedy is ignoreip: write the addresses your users come from
#   (the office, the VPN) in the file that enables the jail,
#
#       [yuneta-nginx-probe]
#       enabled  = true
#       ignoreip = 127.0.0.1/8 ::1 198.51.100.0/24 2001:db8:10::/48
#
#   ignoreip of a jail REPLACES the one of [DEFAULT]: repeat the loopback.
#   A client banned this way is released with
#
#       sudo fail2ban-client set yuneta-nginx-probe unbanip 203.0.113.7
#
#   On a node whose users come from any address the risk stays for as long
#   as the jail is on. Weigh it before you enable the jail there.
#   Three is not a hair trigger here. The filter matches nothing a person or
#   an honest crawler sends, so the first request is already the answer; three
#   only covers a shared address whose neighbour is infected.
maxretry = 3
findtime = 10m
bantime  = 1d

#   Kept alongside for what it covers and this one does not: roundcube, horde,
#   phpMyAdmin, cgi-bin, mysqladmin.
[nginx-botsearch]
enabled  = false
port     = http,https
backend  = auto
logpath  = /yuneta/bin/*/logs/access.log
           /yuneta/bin/*/nginx/logs/access.log
maxretry = 3
findtime = 10m
bantime  = 1d
EOF
chmod 0644 "${STAGE}/etc/fail2ban/jail.d/yuneta-nginx.conf"



# --- SysV init script: the same text as the .deb's and yuno_agent/service/ (a source node installs that copy) ---
cat > "${STAGE}/etc/init.d/yuneta_agent" <<'EOF'
#!/bin/sh
# chkconfig: 2345 90 10
# description: Yuneta Agent service (yunos + selected web server)
### BEGIN INIT INFO
# Provides:          yuneta_agent
# Required-Start:    $local_fs $remote_fs $network $time $syslog $named
# Required-Stop:     $local_fs $remote_fs $network $time $syslog $named
# Default-Start:     2 3 4 5
# Default-Stop:      0 1 6
# Short-Description: Yuneta Agent service
# Description:       Start/stop Yuneta Agent yunos and the web server (nginx)
### END INIT INFO

# Keep it simple: Yuneta handles its own daemon/watchdog. No start-stop-daemon here.
set -eu

YUNETA_DIR="/yuneta"
RUN_AS="yuneta"

AGENT1_BIN="${YUNETA_DIR}/agent/yuneta_agent"
AGENT1_CFG="${YUNETA_DIR}/agent/yuneta_agent.json"

AGENT2_BIN="${YUNETA_DIR}/agent/yuneta_agent22"
AGENT2_CFG="${YUNETA_DIR}/agent/yuneta_agent22.json"

# Under systemd the two agents run in units of their own (since 7.25.22),
# yuneta_agent.service and yuneta_agent22.service, and this script drives the
# units: an agent started here by hand would run OUTSIDE its unit, where
# systemd does not see it. The pair, as the script always did: start both
# (agent22 only once the main agent answers a command, so a broken binary
# never takes both down), stop the main agent alone (agent22, the escape
# hatch, stays, as the SysV stop always left it), status of both. A main
# agent that does not start, or does not answer, leaves a running agent22
# as it was; an agent22 that does not run is started even then. Without the
# units there is no wait: a --start of a running agent ends at once (each
# agent refuses a second copy of itself), so a running agent22 stays as it
# was and one that does not run is started. Debian's init-functions
# would redirect the script to yuneta_agent.service alone, so that redirect
# is skipped: it is done here, for both. `service yuneta_agent22 stop` and
# `systemctl` still drive each unit by itself.
UNITS=0
if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    for _d in /usr/lib/systemd/system /lib/systemd/system /etc/systemd/system; do
        if [ -f "$_d/yuneta_agent.service" ]; then
            UNITS=1
        fi
    done
fi
if [ "$UNITS" = "1" ]; then
    SYSTEMCTL_SKIP_REDIRECT=1
    export SYSTEMCTL_SKIP_REDIRECT
fi

# We only use log_daemon_msg / log_end_msg, and define them ourselves.
# Do NOT source /etc/init.d/functions: on RHEL it references unset vars
# (e.g. SYSTEMCTL_SKIP_REDIRECT) and, under this script's `set -u`, sourcing
# it aborts the whole init script with "unbound variable" BEFORE the agent
# is ever launched — which is exactly why the service "failed" while the
# binary itself was fine. Debian's /lib/lsb/init-functions is set -u-clean,
# so use it when present (guarded just in case it pulls in functions).
log_daemon_msg() { echo "$@"; }
log_end_msg() { [ "$1" -eq 0 ] && echo "OK" || echo "FAIL ($1)"; }
if [ -r /lib/lsb/init-functions ]; then
    set +u
    . /lib/lsb/init-functions
    set -u
fi

_set_limits() {
    ulimit -c unlimited || true
    # io_uring rings are pinned memory shared per user (see the memlock note in
    # /etc/security/limits.d/99-yuneta-core.conf). pam_limits does not reach
    # every boot path that starts this script, so raise it here as well.
    ulimit -l unlimited 2>/dev/null || true
    # Open files: up to fs.nr_open (4000000, /etc/sysctl.d/99-yuneta-core.conf),
    # the value pam_limits gives to "nofile unlimited". Linux refuses unlimited
    # for RLIMIT_NOFILE; the agents and their yunos inherit what is set here.
    TARGET="$(cat /proc/sys/fs/nr_open 2>/dev/null || echo 1048576)"
    ulimit -Hn "$TARGET" 2>/dev/null || true
    if ! ulimit -Sn "$TARGET" 2>/dev/null; then
        logger -t yuneta_agent_init "cannot raise open files to $TARGET: soft $(ulimit -Sn), hard $(ulimit -Hn)"
    fi
}

_run_as_yuneta() {
    su -s /bin/sh - "$RUN_AS" -c "$*"
}

# An agent running OUTSIDE its unit (started by hand with --start) is stopped
# first with its own --stop: the unit started beside it would find it running
# and leave. The same transition the packages do on upgrade. Found as its
# own --stop finds it, by the base name of its argv[0], not by its name: this
# script is named yuneta_agent too, `pgrep -x yuneta_agent` finds it, and its
# argv[0] is its shell. Not by its executable (up to 7.30.17): root without
# CAP_SYS_PTRACE cannot read it, and it is another path when /yuneta is a
# symlink or the binary was renamed.
_agent_outside_unit() {
    _a="$1"
    for _p in $(pgrep -x "$_a" 2>/dev/null); do
        _argv0="$(tr '\0' '\n' 2>/dev/null < "/proc/$_p/cmdline" | head -n 1)"
        if [ "${_argv0##*/}" = "$_a" ]; then
            return 0
        fi
    done
    return 1
}

_agent_runs() {
    if [ "$(systemctl show -p MainPID --value "${1}.service")" != "0" ]; then
        return 0
    fi
    _agent_outside_unit "$1"
}

_start_unit() {
    _a="$1"
    if [ "$(systemctl show -p MainPID --value "${_a}.service")" = "0" ] && _agent_outside_unit "$_a"; then
        _run_as_yuneta "exec /yuneta/agent/${_a} --config-file=/yuneta/agent/${_a}.json --stop" || true
    fi
    systemctl start "${_a}.service"
}

# The check of `yunetas restart-agents` and of the packages' postinst:
# '*list-realms' on the local url of the main agent, for up to 60 s. The
# units are Type=forking, so a start succeeds when the process has forked,
# not when the agent works. A ycommand with no agent to talk to retries for
# ever, so each try has its own timeout. The clock is /proc/uptime, which no
# change of the date moves.
_main_agent_answers() {
    if [ ! -x /yuneta/bin/ycommand ]; then
        echo "/yuneta/bin/ycommand is not there: cannot tell whether yuneta_agent answers" >&2
        return 1
    fi
    _deadline=$(( $(cut -d. -f1 /proc/uptime) + 60 ))
    while [ "$(cut -d. -f1 /proc/uptime)" -lt "$_deadline" ]; do
        if _run_as_yuneta "timeout 10 /yuneta/bin/ycommand -c '*list-realms'" >/dev/null 2>&1; then
            return 0
        fi
        sleep 1
    done
    return 1
}

start_yunos() {
    RC1=1
    RC2=1
    if [ "$UNITS" = "1" ]; then
        log_daemon_msg "Starting yuneta_agent (systemd unit)"
        _start_unit yuneta_agent && RC1=0 || RC1=$?
        log_end_msg $RC1
        logger -t yuneta_agent_init "start yuneta_agent.service rc=$RC1"
        _main_failed=""
        if [ "$RC1" -ne 0 ]; then
            _main_failed="did not start: systemctl status yuneta_agent"
        elif ! _main_agent_answers; then
            _main_failed="started but does not answer '*list-realms' on its local url in 60 s: journalctl -u yuneta_agent"
        fi
        if [ -n "$_main_failed" ]; then
            if _agent_runs yuneta_agent22; then
                echo "WARNING: yuneta_agent.service ${_main_failed}. yuneta_agent22 left as it was: it is the way into the node" >&2
                logger -t yuneta_agent_init "yuneta_agent.service ${_main_failed}; yuneta_agent22 left as it was"
                return 1    # never both down
            fi
            echo "WARNING: yuneta_agent.service ${_main_failed}. yuneta_agent22 did not run: it is started, as a way into the node" >&2
            logger -t yuneta_agent_init "yuneta_agent.service ${_main_failed}; yuneta_agent22 did not run, started"
        fi
        log_daemon_msg "Starting yuneta_agent22 (systemd unit)"
        _start_unit yuneta_agent22 && RC2=0 || RC2=$?
        log_end_msg $RC2
        logger -t yuneta_agent_init "start yuneta_agent22.service rc=$RC2"
        if [ -n "$_main_failed" ]; then
            return 1
        fi
        return $RC2     # up to 7.25.22-3: 0, whatever the unit answered
    fi
    if [ -x /usr/libexec/yuneta/yuneta-node-uuid ]; then
        /usr/libexec/yuneta/yuneta-node-uuid ensure || true
    fi
    if [ -x /usr/libexec/yuneta/yuneta-agent-cert ]; then
        /usr/libexec/yuneta/yuneta-agent-cert ensure || true
    fi
    _set_limits

    if [ -x "$AGENT1_BIN" ]; then
        log_daemon_msg "Starting yuneta_agent"
        _run_as_yuneta "exec /yuneta/agent/yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json --start" && RC1=0 || RC1=$?
        log_end_msg $RC1
        logger -t yuneta_agent_init "start yuneta_agent rc=$RC1"
    else
        echo "WARN: $AGENT1_BIN not found or not executable" >&2
        logger -t yuneta_agent_init "start yuneta_agent skipped: not executable"
    fi

    if [ -x "$AGENT2_BIN" ]; then
        log_daemon_msg "Starting yuneta_agent22"
        _run_as_yuneta "exec /yuneta/agent/yuneta_agent22 --config-file=/yuneta/agent/yuneta_agent22.json --start" && RC2=0 || RC2=$?
        log_end_msg $RC2
        logger -t yuneta_agent_init "start yuneta_agent22 rc=$RC2"
    else
        echo "WARN: $AGENT2_BIN not found or not executable" >&2
        logger -t yuneta_agent_init "start yuneta_agent22 skipped: not executable"
    fi

    if [ "$RC1" -eq 0 ] || [ "$RC2" -eq 0 ]; then
        return 0
    fi
    return 1
}

# ---------------- Web server: owned by systemd ----------------
#
#   The web server is NOT started from here any more. It has its own unit,
#   yuneta-webserver.service, so that systemd supervises the real master
#   process. Starting it from here as well is how a second master ends up
#   dying with "Address already in use" while the first one keeps serving.
#
#   These wrappers stay so that `service yuneta_agent {start,stop,status}`
#   still answers for the whole node, which is what an operator expects.
WEBUNIT="yuneta-webserver.service"

start_web() {
    if command -v systemctl >/dev/null 2>&1; then
        systemctl start "$WEBUNIT" >/dev/null 2>&1 || true
    fi
}

stop_web() {
    if command -v systemctl >/dev/null 2>&1; then
        systemctl stop "$WEBUNIT" >/dev/null 2>&1 || true
    fi
}

status_web() {
    if command -v systemctl >/dev/null 2>&1; then
        if systemctl is-active --quiet "$WEBUNIT"; then
            echo "web: running ($(/yuneta/bin/yuneta-webserver type 2>/dev/null));"
            return 0
        fi
    fi
    echo "web: not running;"
    return 3
}
# ----------------------------------------------------------------

status_yunos() {
    S=3
    MSG=""

    if [ "$UNITS" = "1" ]; then
        for _a in yuneta_agent yuneta_agent22; do
            if systemctl is-active --quiet "${_a}.service"; then
                MSG="$MSG ${_a}: running;"
                S=0
            elif _agent_outside_unit "$_a"; then
                # up to 7.25.22-3 it read "not running"
                MSG="$MSG ${_a}: running OUTSIDE its unit (start puts it back);"
                S=0
            else
                MSG="$MSG ${_a}: not running;"
            fi
        done
        echo "$MSG"
        return $S
    fi

    if command -v pgrep >/dev/null 2>&1; then
        if pgrep -u "$RUN_AS" -f "/agent/yuneta_agent( |$)" >/dev/null; then
            MSG="$MSG yuneta_agent: running;"; S=0
        else
            MSG="$MSG yuneta_agent: not running;"
        fi
        if pgrep -u "$RUN_AS" -f "/agent/yuneta_agent22( |$)" >/dev/null; then
            MSG="$MSG yuneta_agent22: running;"; S=0
        else
            MSG="$MSG yuneta_agent22: not running;"
        fi
    else
        if pidof -x yuneta_agent >/dev/null 2>&1; then MSG="$MSG yuneta_agent: running;"; S=0; else MSG="$MSG yuneta_agent: not running;"; fi
        if pidof -x yuneta_agent22 >/dev/null 2>&1; then MSG="$MSG yuneta_agent22: running;"; S=0; else MSG="$MSG yuneta_agent22: not running;"; fi
    fi

    echo "$MSG"
    return $S
}

stop_yunos() {
    RC1=0
    RC2=0

    if [ "$UNITS" = "1" ]; then
        log_daemon_msg "Stopping yuneta_agent (systemd unit)"
        systemctl stop yuneta_agent.service && RC1=0 || RC1=$?
        log_end_msg $RC1
        logger -t yuneta_agent_init "stop yuneta_agent.service rc=$RC1"
        return $RC1     # up to 7.25.22-3: 0, whatever the unit answered
    fi

    if [ -x "$AGENT1_BIN" ]; then
        log_daemon_msg "Stopping yuneta_agent"
        _run_as_yuneta "exec /yuneta/agent/yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json --stop" && RC1=0 || RC1=$?
        log_end_msg $RC1
        logger -t yuneta_agent_init "stop yuneta_agent rc=$RC1"
    else
        logger -t yuneta_agent_init "stop yuneta_agent skipped: not executable"
    fi

    return 0
}

RC=0
case "$1" in
    start)
        start_yunos || RC=$?
        start_web
        ;;
    stop)
        stop_web
        stop_yunos || RC=$?
        ;;
    restart|force-reload)
        stop_web || true
        stop_yunos || true
        start_yunos || RC=$?
        start_web
        ;;
    status)
        status_yunos || RC=$?
        status_web || true
        ;;
    *)
        echo "Usage: $0 {start|stop|restart|force-reload|status}"
        exit 2
        ;;
esac

exit $RC     # the agents' answer (up to 7.25.22-3: always 0)
EOF
chmod 0755 "${STAGE}/etc/init.d/yuneta_agent"

# --- The agents as native systemd units ---
#
# yuneta_agent.service has the name of the SysV script, so systemd takes it
# instead of the unit it generated from /etc/init.d/yuneta_agent, and
# yuneta_agent22.service is the escape hatch's own: independent, either can
# stop or fail while the other keeps the node reachable. Up to 7.25.21
# systemd did not see an agent started outside the generated unit (by hand,
# by an xscript), and `systemctl status yuneta_agent` answered "inactive"
# while it ran -- a Rocky 9.7 test node, 2026-09-28. The units carry
# their reasons (Type=forking + the watcher's --pid-file, KillMode=process,
# Restart=no); the files are packages/templates/yuneta_agent{,22}.service.
mkdir -p "${STAGE}/usr/lib/systemd/system"
for _unit in yuneta_agent.service yuneta_agent22.service; do
    install -m 0644 "${YUNETAS_BASE}/packages/templates/${_unit}" \
        "${STAGE}/usr/lib/systemd/system/${_unit}"
done

# --- The node uuid, derived from the hardware ---
#
# node_uuid() reads /yuneta/store/agent/uuid/uuid.json and, when it is
# missing, writes a random uuid: a reinstall changed the identity of a node,
# and a disk image carried one identity to every box written from it. This
# script derives it from the hardware instead; the postinst and both agent
# units (ExecStartPre=+) run it as root. It lives in /usr/libexec/yuneta, root's:
# under /yuneta (yuneta's, chown -R below) yuneta could rewrite what root
# runs. Its header has the sources and how it drops to yuneta for the files.
# /usr/libexec and not /usr/lib: SELinux labels the first bin_t, which systemd
# may exec, and the second lib_t (the 203/EXEC of yuneta-webserver, below).
install -d -m 0755 "${STAGE}/usr/libexec/yuneta"
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-node-uuid" \
    "${STAGE}/usr/libexec/yuneta/yuneta-node-uuid"
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-agent-cert" \
    "${STAGE}/usr/libexec/yuneta/yuneta-agent-cert"
# The label of the node (its uuid as a QR code), run by hand when a box is
# installed: beside yuneta-node-uuid, whose `show` it reads. Its QR needs
# qrencode (Recommends). yuneta-label-print sends it to a Brother QL label
# printer (--print), which needs rsvg-convert and python3 (Recommends).
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-node-label" \
    "${STAGE}/usr/libexec/yuneta/yuneta-node-label"
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-label-print" \
    "${STAGE}/usr/libexec/yuneta/yuneta-label-print"
# The short command of the operator: ylabel = sudo yuneta-node-label
# --title CONTROLLER --print. In /yuneta/bin (on the PATH), run as yuneta:
# it asks sudo for the root-owned tool alone.
install -m 0755 "${YUNETAS_BASE}/packages/templates/ylabel" \
    "${STAGE}/yuneta/bin/ylabel"
# The root half of install-package of yuneta_agent22: it downloads, checks
# and installs a yuneta-agent package in a transient unit (sudo -n). Here and
# not written by agent22 into /yuneta, where yuneta could change what root
# runs. Its header has the layout and the checks.
install -m 0755 "${YUNETAS_BASE}/packages/templates/install-package" \
    "${STAGE}/usr/libexec/yuneta/install-package"
# What the unit of the web server runs (7.34.48+): it starts nginx as yuneta
# when the configuration allows it, else as root. Root's, so root runs no
# file of /yuneta to start it. Its header has the rule.
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-webserver" \
    "${STAGE}/usr/libexec/yuneta/yuneta-webserver"
# The root half of the certificate commands of the agent (7.34.48+): certbot
# runs as root, the agent writes only the data of a request. Its header has
# the layout and the checks.
install -m 0755 "${YUNETAS_BASE}/packages/templates/node-certs" \
    "${STAGE}/usr/libexec/yuneta/node-certs"
# fail2ban of the node (7.43.0+): the jails of the web server, on, with bans
# that reach the firewall. The package runs it when its install ends (%transfiletriggerin)
# and an operator runs it by hand. With it, the two scripts of tools/fail2ban
# that it calls: root runs no file of /yuneta, where tools/ is.
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-fail2ban" \
    "${STAGE}/usr/libexec/yuneta/yuneta-fail2ban"
install -m 0755 "${YUNETAS_BASE}/tools/fail2ban/install-probe-ban-escalation.sh" \
    "${STAGE}/usr/libexec/yuneta/install-probe-ban-escalation.sh"
install -m 0755 "${YUNETAS_BASE}/tools/fail2ban/make-fail2ban-log-readable.sh" \
    "${STAGE}/usr/libexec/yuneta/make-fail2ban-log-readable.sh"

# --- The node's web server, as its own unit ---
#
# It used to be started by /etc/init.d/yuneta_agent, which ran nginx and let it
# daemonize. Nothing owned it after that: a later `start` found nothing running
# and tried again, and the new master died with "Address already in use" while
# the old one kept serving. Measured on a Rocky 9 test node, 2026-08-09.
mkdir -p "${STAGE}/usr/lib/systemd/system"
cat > "${STAGE}/usr/lib/systemd/system/yuneta-webserver.service" <<'EOF'
[Unit]
Description=Yuneta node web server (nginx)
Documentation=https://doc.yuneta.io/installation
After=network-online.target
Wants=network-online.target

[Service]
Type=exec
ExecStart=/usr/libexec/yuneta/yuneta-webserver run
ExecReload=/usr/libexec/yuneta/yuneta-webserver reload

#   SIGQUIT is the graceful shutdown of nginx: it finishes the requests in
#   flight. The default SIGTERM is the fast one, which cuts them.
KillSignal=SIGQUIT
KillMode=mixed
TimeoutStopSec=30

#   Every 2 s, with no limit. The .deb makes the wait grow to 1 minute
#   (RestartSteps, RestartMaxDelaySec): they are of systemd 254, and EL9 has
#   252, which only warns that it does not know them.
Restart=on-failure
RestartSec=2

#   OOMPolicy=continue: the OOM killer kills ONE process with SIGKILL. When
#   it is a worker, the master starts a new one; when it is the master,
#   Restart=on-failure starts the server again. systemd's default, stop,
#   ended the whole server when the OOM killer killed one worker, and the
#   requests in flight with it (7.34.23).
OOMPolicy=continue

[Install]
WantedBy=multi-user.target
EOF
chmod 0644 "${STAGE}/usr/lib/systemd/system/yuneta-webserver.service"

# --- The wrapper the unit calls ---
#
# The single place that names the web server binary: the unit, the init
# script and the package scripts ask it to run, quit or stop the server.
# nginx is the only web server. Up to 7.34.0 a node could serve with
# openresty instead, named in /etc/yuneta/webserver, and this wrapper read
# that file.
cat > "${STAGE}/yuneta/bin/yuneta-webserver" <<'EOF'
#!/bin/sh
#######################################################################
#   yuneta-webserver: run the node's web server in the foreground.
#
#   'run'  exec the server with 'daemon off'. What the unit runs since
#          7.34.48, /usr/libexec/yuneta/yuneta-webserver, when it is there:
#          as yuneta-web (7.47.0+) or yuneta when the configuration allows it.
#   'quit' ask a server started the old way to finish and go. Neither this
#          nor 'stop' runs nginx when logs/ is of yuneta-web: nginx of root
#          opens logs/error.log and signals the pid of logs/nginx.pid,
#          whatever that user left there.
#   'type' print which server this node runs: always nginx. Kept for the
#          scripts that ask it, from the time of two servers.
#
#           Copyright (c) 2026-2027, ArtGins.
#           All Rights Reserved.
#######################################################################
set -eu

BIN="/yuneta/bin/nginx/sbin/nginx"
PROGRAM="/usr/libexec/yuneta/yuneta-webserver"

signal_old_server() {    # quit or stop
    if [ "$(stat -c %U /yuneta/bin/nginx/logs 2>/dev/null)" = "yuneta-web" ]; then
        echo "yuneta-webserver: the web server runs as yuneta-web: use 'systemctl stop yuneta-webserver'," >&2
        echo "or with no systemd, as root: pkill -QUIT -o -x -u yuneta-web nginx" >&2
        exit 1
    fi
    if [ -x "$BIN" ]; then
        "$BIN" -s "$1" || true
    fi
}

case "${1:-}" in
    run)
        if [ -x "$PROGRAM" ]; then
            exec "$PROGRAM" run
        fi
        if [ ! -x "$BIN" ]; then
            echo "yuneta-webserver: nginx binary not found: $BIN" >&2
            exit 1
        fi
        #
        #   'daemon off' is what makes this supervisable. Without it the
        #   process forks away and systemd is left holding a pid that exited.
        #
        exec "$BIN" -g 'daemon off;'
        ;;
    quit)
        signal_old_server quit
        ;;
    stop)
        #
        #   The fast shutdown. 'quit' waits for the requests in flight, which
        #   on a node with websockets means for ever.
        #
        signal_old_server stop
        ;;
    type)
        echo "nginx"
        ;;
    *)
        echo "Usage: $0 {run|quit|stop|type}" >&2
        exit 2
        ;;
esac

exit 0
EOF
chmod 0755 "${STAGE}/yuneta/bin/yuneta-webserver"

install -m 0755 "${STAGE}/etc/init.d/yuneta_agent" "${STAGE}/yuneta/agent/service/yuneta_agent"

# --- service helpers: the same text as the .deb's and yuno_agent/service/ (update-rc.d or chkconfig) ---
cat > "${STAGE}/yuneta/agent/service/install-yuneta-service.sh" <<'EOF'
#!/bin/sh
#######################################################################
# Install the service: the systemd units, or the SysV script elsewhere
#######################################################################
set -eu

# An /etc/init.d/yuneta_agent of an earlier agent is replaced by this one's,
# the old one kept beside it, not executable (up to 7.30.16 it was kept, and
# a node without systemd started the agents without the node uuid and the
# agent's pair). Compared with sha256sum (coreutils): a minimal RHEL has no
# cmp (diffutils)
if [ -e /etc/init.d/yuneta_agent ] \
        && [ "$(sha256sum < /yuneta/agent/service/yuneta_agent)" != "$(sha256sum < /etc/init.d/yuneta_agent)" ]; then
    _old="/etc/init.d/yuneta_agent.$(date +%Y%m%d%H%M%S).bak"
    install -m 0644 /etc/init.d/yuneta_agent "$_old"
    install -m 0755 /yuneta/agent/service/yuneta_agent /etc/init.d/yuneta_agent
    echo "/etc/init.d/yuneta_agent replaced by this agent's, the old one kept as $_old"
fi

# The units only where they are, as the SysV script decides: up to 7.30.16 a
# systemd without them stopped the agents and left them down
UNITS=0
if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    for _d in /usr/lib/systemd/system /lib/systemd/system /etc/systemd/system; do
        if [ -f "$_d/yuneta_agent.service" ]; then
            UNITS=1
        fi
    done
fi

# The main agent first, and agent22 only once the main agent ANSWERS a
# command, as the postinst of the packages does: the units are
# Type=forking, so `systemctl restart` succeeds when the process has
# forked, not when the agent works. A main agent that does not restart, or
# does not answer, leaves a running agent22 on its old binary: the way into
# the node. An agent22 that does not run has nothing to keep, and is
# started even then. Each agent running outside its unit is stopped first
# with its own --stop.
_agent_outside_unit() {
    # found as its own --stop finds it, by the base name of its argv[0]:
    # its executable may be replaced, renamed, behind a symlink, or
    # unreadable for a root without CAP_SYS_PTRACE
    for _p in $(pgrep -x "$1" 2>/dev/null); do
        _argv0="$(tr '\0' '\n' 2>/dev/null < "/proc/$_p/cmdline" | head -n 1)"
        if [ "${_argv0##*/}" = "$1" ]; then
            return 0
        fi
    done
    return 1
}
_agent_runs() {
    if [ "$(systemctl show -p MainPID --value "${1}.service")" != "0" ]; then
        return 0
    fi
    _agent_outside_unit "$1"
}
_agent_into_its_unit() {
    _a="$1"
    if [ "$(systemctl show -p MainPID --value "${_a}.service")" = "0" ] && _agent_outside_unit "$_a"; then
        su -s /bin/sh -c "/yuneta/agent/${_a} --config-file=/yuneta/agent/${_a}.json --stop" yuneta || true
        sleep 2
    fi
    systemctl restart "${_a}.service"
}
# The check of `yunetas restart-agents`: '*list-realms' on the local url of
# the main agent, for up to 60 s. A ycommand with no agent to talk to
# retries for ever, so each try has its own timeout. The clock is
# /proc/uptime, which no change of the date moves.
_main_agent_answers() {
    if [ ! -x /yuneta/bin/ycommand ]; then
        echo "/yuneta/bin/ycommand is not there: cannot tell whether yuneta_agent answers" >&2
        return 1
    fi
    _deadline=$(( $(cut -d. -f1 /proc/uptime) + 60 ))
    while [ "$(cut -d. -f1 /proc/uptime)" -lt "$_deadline" ]; do
        if su -s /bin/sh -c "timeout 10 /yuneta/bin/ycommand -c '*list-realms'" yuneta >/dev/null 2>&1; then
            return 0
        fi
        sleep 1
    done
    return 1
}

if [ "$UNITS" = "1" ]; then
    systemctl daemon-reload || true
    systemctl enable yuneta_agent.service yuneta_agent22.service || true
    _main_failed=""
    if ! _agent_into_its_unit yuneta_agent; then
        _main_failed="did not restart: systemctl status yuneta_agent"
    elif ! _main_agent_answers; then
        _main_failed="restarted but does not answer '*list-realms' on its local url in 60 s: journalctl -u yuneta_agent"
    fi
    if [ -z "$_main_failed" ]; then
        if ! _agent_into_its_unit yuneta_agent22; then
            echo "ERROR: systemctl restart yuneta_agent22.service failed: systemctl status yuneta_agent22" >&2
            exit 1
        fi
        exit 0
    fi
    if _agent_runs yuneta_agent22; then
        echo "ERROR: yuneta_agent.service ${_main_failed}. yuneta_agent22 left as it was: it is the way into the node" >&2
        exit 1
    fi
    echo "ERROR: yuneta_agent.service ${_main_failed}. yuneta_agent22 did not run: it is started, as a way into the node" >&2
    if ! _agent_into_its_unit yuneta_agent22; then
        echo "ERROR: systemctl restart yuneta_agent22.service failed: systemctl status yuneta_agent22" >&2
    fi
    exit 1
fi

if [ ! -x "/etc/init.d/yuneta_agent" ]; then
    install -m 0755 /yuneta/agent/service/yuneta_agent /etc/init.d/yuneta_agent
fi

# Enable the SysV service and start it: update-rc.d and invoke-rc.d on
# Debian, chkconfig and service on Red Hat
if [ -x /usr/sbin/update-rc.d ]; then
    /usr/sbin/update-rc.d yuneta_agent defaults >/dev/null 2>&1 || true
elif command -v chkconfig >/dev/null 2>&1; then
    chkconfig --add yuneta_agent >/dev/null 2>&1 || true
    chkconfig yuneta_agent on    >/dev/null 2>&1 || true
fi
if command -v invoke-rc.d >/dev/null 2>&1; then
    invoke-rc.d yuneta_agent start || true
elif command -v service >/dev/null 2>&1; then
    service yuneta_agent start || true
else
    /etc/init.d/yuneta_agent start || true
fi
exit 0
EOF
chmod 0755 "${STAGE}/yuneta/agent/service/install-yuneta-service.sh"

cat > "${STAGE}/yuneta/agent/service/remove-yuneta-service.sh" <<'EOF'
#!/bin/sh
#######################################################################
# Disable the service: the systemd units (both agents: the package goes),
# and the SysV runlevel links (update-rc.d on Debian, chkconfig on Red
# Hat; the script itself stays)
#######################################################################
set -eu
if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
    systemctl disable --now yuneta_agent.service yuneta_agent22.service >/dev/null 2>&1 || true
fi
if command -v invoke-rc.d >/dev/null 2>&1; then
    invoke-rc.d yuneta_agent stop || true
elif command -v service >/dev/null 2>&1; then
    service yuneta_agent stop || true
else
    /etc/init.d/yuneta_agent stop || true
fi
if command -v systemctl >/dev/null 2>&1; then
    systemctl disable --now yuneta-core-pattern.service >/dev/null 2>&1 || true
    systemctl disable --now yuneta-webserver.service >/dev/null 2>&1 || true
fi
if [ -x /usr/sbin/update-rc.d ]; then
    /usr/sbin/update-rc.d -f yuneta_agent remove >/dev/null 2>&1 || true
elif command -v chkconfig >/dev/null 2>&1; then
    chkconfig --del yuneta_agent >/dev/null 2>&1 || true
fi
exit 0
EOF
chmod 0755 "${STAGE}/yuneta/agent/service/remove-yuneta-service.sh"

# --- Certbot installer (EPEL, RHEL/Rocky) ---
cat > "${STAGE}/yuneta/bin/install-certbot.sh" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# Install certbot on RHEL/Rocky/Alma from EPEL.
#######################################################################
set -euo pipefail

need_root() {
    if [ "${EUID:-$(id -u)}" -ne 0 ]; then
        if command -v sudo >/dev/null 2>&1; then
            exec sudo -E bash "$0" "$@"
        fi
        echo "This script must run as root (or install sudo)." >&2
        exit 1
    fi
}
need_root "$@"

if ! command -v dnf >/dev/null 2>&1; then
    echo "dnf not found; this helper supports RHEL/Rocky/Alma/Fedora only." >&2
    exit 1
fi

# certbot lives in EPEL on EL9
dnf -y install epel-release || true
dnf -y install certbot

install -d -m 0755 /etc/letsencrypt/renewal-hooks/deploy

# certbot's own scriptlet enables certbot-renew.timer but does NOT start it,
# and says so. Enabled-not-started means renewals do not begin until the node
# reboots — while the Debian side gets a live timer from the snap in the same
# run. Start it here so a certificate issued today actually renews.
if command -v systemctl >/dev/null 2>&1; then
    if systemctl enable --now certbot-renew.timer >/dev/null 2>&1; then
        echo "[i] certbot-renew.timer enabled and started."
    else
        echo "[!] Could not start certbot-renew.timer — certificates will NOT" >&2
        echo "    auto-renew. Start it by hand:" >&2
        echo "        systemctl enable --now certbot-renew.timer" >&2
    fi
fi

echo
echo "[i] Certbot version:"
certbot --version || true

cat <<'HINT'

Your .rpm already installs a deploy hook at:
/etc/letsencrypt/renewal-hooks/deploy/reload-certs
It copies renewed certs to /yuneta/store/certs/, reloads the selected web
server, and hot-reloads TLS in every running yuno.

DNS-01 with a provider plugin: EPEL packages them as ordinary rpms, so it is
just another install -- no snap, no trust acknowledgement:

  dnf install python3-certbot-dns-<provider>     # ovh, cloudflare, route53, ...

Verify with `certbot plugins`. (Do not check availability with
`dnf list --available`: it hides what is already installed and will tell you
the plugin does not exist when it is sitting right there.)

certbot's systemd renewal timer was enabled and started above; check it with:
  systemctl list-timers certbot-renew.timer
HINT
EOF
chmod 0755 "${STAGE}/yuneta/bin/install-certbot.sh"

# --- Let's Encrypt deploy hook (packages/templates, the same as the .deb's) ---
install -m 0755 "${YUNETAS_BASE}/packages/templates/reload-certs" "${STAGE}/etc/letsencrypt/renewal-hooks/deploy/reload-certs"

# --- Restart helper (RHEL: service / init.d) ---
cat > "${STAGE}/yuneta/bin/restart-yuneta" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# Restart Yuneta stack. If root, prefer service restart; otherwise
# yshutdown of the yunos + a restart of the agent's unit (sudo -n
# systemctl), or yshutdown + agent start on a node without the units.
# The arguments go to yshutdown (-s: logcenter is not stopped).
#######################################################################
set -euo pipefail

if [ "${EUID:-$(id -u)}" -eq 0 ]; then
    if command -v service >/dev/null 2>&1; then
        service yuneta_agent restart || true
        exit 0
    fi
    if [ -x /etc/init.d/yuneta_agent ]; then
        /etc/init.d/yuneta_agent restart || true
        exit 0
    fi
fi

#
#   Not root (the certbot hook, logcenter on a queue alarm: user yuneta).
#   With the agents' units the agent is restarted IN its unit, through
#   systemd: one started with --start runs outside it, where systemd does
#   not see it and the next boot does not start it (up to 7.25.22 it was
#   started that way). The yunos are stopped first (yshutdown
#   --no-kill-agent, plus the arguments given: -s keeps logcenter, the
#   caller on a queue alarm), and the agent starts them again. agent22 is
#   not touched.
#
#   "The units are there" is a question about FILES, answered without
#   systemd: up to 7.31.29 it was `systemctl cat`, which fails as yuneta on
#   a node with no system D-Bus for it, and sent a node WITH units to the
#   branch below.
#
SYSTEMD_RUN_DIR="/run/systemd/system"
AGENT_UNIT_FILES="/etc/systemd/system/yuneta_agent.service /usr/lib/systemd/system/yuneta_agent.service /lib/systemd/system/yuneta_agent.service"
has_agent_unit=0
for _f in $AGENT_UNIT_FILES; do
    if [ -f "$_f" ]; then
        has_agent_unit=1
    fi
done
if [ -d "$SYSTEMD_RUN_DIR" ] && [ "$has_agent_unit" -eq 1 ]; then
    if ! sudo -n -l systemctl restart yuneta_agent.service >/dev/null 2>&1; then
        echo "restart-yuneta: not allowed to restart yuneta_agent.service (sudo -n systemctl): nothing done" >&2
        exit 1
    fi
    if [ -x /yuneta/bin/yshutdown ]; then
        /yuneta/bin/yshutdown --no-kill-agent "$@" || true
        sleep 1
    fi
    if ! sudo -n systemctl restart yuneta_agent.service; then
        echo "restart-yuneta: systemctl restart yuneta_agent.service FAILED: see journalctl -u yuneta_agent" >&2
        exit 1
    fi
    exit 0
fi

# No units (a node before 7.25.22): yshutdown + agent start, as always.
# Not from the transient unit of the certbot hook (yuneta-restart-*): its
# KillMode is control-group, so an agent started with --start there would
# die with it when this script ends, its yunos with it. Elsewhere it is
# fine: logcenter runs under the agent, whose process (SysV, or the unit of
# a node with units, KillMode=process) does not take the new agent down.
# The cgroup decides, not INVOCATION_ID: logcenter inherits the agent's,
# and an INVOCATION_ID that refused would refuse logcenter too.
CGROUP_FILE="/proc/self/cgroup"
if grep -qE '/yuneta-restart-[0-9]+\.service$' "$CGROUP_FILE" 2>/dev/null; then
    echo "restart-yuneta: no unit file of yuneta_agent here, and this runs in the transient unit of the certbot hook, where an agent started with --start would die with the unit: not started. Restart the agent by hand" >&2
    exit 1
fi
if [ -x /yuneta/bin/yshutdown ]; then
    /yuneta/bin/yshutdown "$@" || true
    sleep 1
fi
if [ -x /yuneta/agent/yuneta_agent ]; then
    /yuneta/agent/yuneta_agent --start --config-file=/yuneta/agent/yuneta_agent.json || true
fi
EOF
chmod 0755 "${STAGE}/yuneta/bin/restart-yuneta"

# --- Helper: check queues of messages (verbatim) ---
cat > "${STAGE}/yuneta/bin/colas2.sh" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# colas2.sh
# Scan two-level queue dirs and call list_queue_msgs2 on each.
#######################################################################
set -euo pipefail

LIST_BIN="/yuneta/bin/list_queue_msgs2"

BASE="/yuneta/store/queues/gate_msgs2"
if [ "$#" -gt 0 ] && [ -d "$1" ]; then
    BASE="$1"
    shift
fi
FWD_ARGS=("$@")

if [ ! -d "$BASE" ]; then
    echo "Directory not found: $BASE" >&2
    exit 1
fi

shopt -s nullglob

found_any=false
for qdir in "$BASE"/*/; do
    qdir="${qdir%/}"
    for q2dir in "$qdir"/*/; do
        q2dir="${q2dir%/}"
        echo "===> ${LIST_BIN} \"$q2dir\" ${FWD_ARGS[*]:-}"
        if [ -x "$LIST_BIN" ]; then
            # An empty FWD_ARGS must expand to nothing: "${FWD_ARGS[@]:-}" gave
            # list_queue_msgs2 a second, empty argument and it answered Usage.
            "$LIST_BIN" "$q2dir" ${FWD_ARGS[@]+"${FWD_ARGS[@]}"}
        else
            echo "ERROR: $LIST_BIN not found or not executable." >&2
            exit 2
        fi
        found_any=true
    done
done

if ! $found_any; then
    echo "No queue subdirectories found under: $BASE"
fi
EOF
chmod 0755 "${STAGE}/yuneta/bin/colas2.sh"

# --- Dev stack installer (RHEL/dnf) ---
cat > "${STAGE}/yuneta/bin/install-yuneta-dev-deps.sh" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# Install recommended developer dependencies for building new Yunos
# on RHEL/Rocky/Alma/Fedora (dnf + EPEL + CRB).
#######################################################################
set -euo pipefail

need_root() {
    if [ "${EUID:-$(id -u)}" -ne 0 ]; then
        if command -v sudo >/dev/null 2>&1; then
            exec sudo -E bash "$0" "$@"
        fi
        echo "This script must run as root (or install sudo)." >&2
        exit 1
    fi
}
need_root "$@"

if ! command -v dnf >/dev/null 2>&1; then
    echo "dnf not found; this helper supports RHEL/Rocky/Alma/Fedora only." >&2
    exit 1
fi

. /etc/os-release 2>/dev/null || true
if [ "${ID:-}" != "fedora" ]; then
    dnf -y install epel-release || true
    if command -v crb >/dev/null 2>&1; then
        crb enable || true
    else
        dnf config-manager --set-enabled crb 2>/dev/null \
            || dnf config-manager --set-enabled powertools 2>/dev/null || true
    fi
fi

PKGS=(
    git mercurial make cmake ninja-build
    gcc clang gcc-c++
    python3-devel python3-pip python3-setuptools
    python3-tkinter python3-wheel python3-websockets
    jansson-devel pcre2-devel liburing-devel
    zlib-devel openssl-devel
    perl dos2unix tree wget
    libpq-devel
    telnet
    patch gettext fail2ban conntrack-tools rsync gh
    pkgconf-pkg-config ca-certificates glibc-devel kernel-headers
    glibc-static libstdc++-static libxcrypt-static
    rpm-build
)

echo "[i] Installing dev packages…"
# Resilient: --setopt=strict=0 installs every package that exists in the
# enabled repos and skips only the unfindable ones. dnf's DEFAULT is an
# all-or-nothing transaction: one missing package (e.g. a CRB-only -devel
# when CRB never enabled) aborts the WHOLE set, leaving nothing installed —
# and the old `|| echo continuing` hid it behind a green "[✓] complete".
# NOTE: use --setopt=strict=0, NOT --skip-unavailable: the latter is dnf5
# (Fedora) only and RHEL 9's dnf4 rejects it ("unrecognized arguments"),
# which would itself abort the whole install.
dnf -y --setopt=strict=0 install "${PKGS[@]}" \
    || echo "[!] dnf returned an error; see the per-package report below"

# Honest report: re-check each requested package so a silently-skipped one is
# visible instead of masked.
MISSING=()
for pkg in "${PKGS[@]}"; do
    if ! rpm -q "$pkg" >/dev/null 2>&1; then
        MISSING+=("$pkg")
    fi
done

if command -v update-ca-trust >/dev/null 2>&1; then
    update-ca-trust || true
fi

# The yunetas CLI, with pipx. kconfiglib is a dependency of the CLI since 1.3.0
# (yunetas menuconfig, yunetas config); --include-deps also puts its scripts
# (menuconfig, alldefconfig) in the PATH. This script runs as root, but the
# CLI must land in the OPERATOR's ~/.local/bin — the staged
# profile.d/yuneta.sh already puts /home/yuneta/.local/bin on PATH. Install
# for 'yuneta' when it exists, else for the sudo caller, else for root.
pipx_user="root"
if id yuneta >/dev/null 2>&1; then
    pipx_user="yuneta"
elif [ -n "${SUDO_USER:-}" ] && [ "${SUDO_USER}" != "root" ]; then
    pipx_user="${SUDO_USER}"
fi
as_pipx_user() {
    if [ "${pipx_user}" = "root" ]; then
        bash -lc "$*"
    else
        runuser -l "${pipx_user}" -c "$*"
    fi
}

# pipx itself: the package of the distro when a repo has it. EPEL 9 had it
# (pipx-1.2.1) and dropped it in 2026, so on RHEL 9 and its clones it comes
# from pip, for that user only (~/.local), and runs as `python3 -m pipx`.
PIPX=""
dnf -y install pipx >/dev/null 2>&1 || true
if as_pipx_user "command -v pipx" >/dev/null 2>&1; then
    PIPX="pipx"
else
    echo "[i] pipx is in no enabled repo; installing it with pip for ${pipx_user}…"
    if as_pipx_user "python3 -m pip install --user pipx"; then
        PIPX="python3 -m pipx"
    fi
fi

if [ -n "${PIPX}" ]; then
    # A kconfiglib of its own (the installation guide asked for one before the
    # CLI carried it, CLI 1.3.0) holds the names of its scripts in
    # ~/.local/bin, and every 'pipx upgrade yunetas' then warns that it does
    # not modify them: removed.
    if as_pipx_user "${PIPX} list --short" 2>/dev/null | grep -q '^kconfiglib '; then
        echo "[i] Removing the kconfiglib of its own (the yunetas CLI carries it since 1.3.0)…"
        as_pipx_user "${PIPX} uninstall kconfiglib" || echo "[!] pipx uninstall kconfiglib failed (continuing)"
    fi
    # An installed CLI is reinstalled at the last version: 'pipx install' of an
    # installed package does nothing, and the CLI of a node stayed at the
    # version of its first install (1.0.7 on a board in 2026-12).
    if as_pipx_user "${PIPX} list --short" 2>/dev/null | grep -q '^yunetas '; then
        echo "[i] Reinstalling yunetas via pipx, last version (user: ${pipx_user})…"
        as_pipx_user "${PIPX} reinstall yunetas" || echo "[!] pipx reinstall yunetas failed (continuing)"
    else
        echo "[i] Installing yunetas via pipx (user: ${pipx_user})…"
        as_pipx_user "${PIPX} install --include-deps yunetas" || echo "[!] pipx install yunetas failed (continuing)"
    fi
else
    echo "[!] pipx could not be installed (dnf and pip failed); the yunetas CLI is not installed." >&2
fi

if [ "${#MISSING[@]}" -eq 0 ]; then
    echo "[✓] Dev environment ready — all ${#PKGS[@]} packages installed."
else
    echo "[!] ${#MISSING[@]} package(s) NOT installed: ${MISSING[*]}" >&2
    echo "[!] A missing -devel/-static usually means EPEL or CRB is not" >&2
    echo "[!] enabled. Enable them and re-run this script:" >&2
    echo "[!]     sudo dnf install -y epel-release" >&2
    echo "[!]     sudo crb enable   # or: sudo dnf config-manager --set-enabled crb" >&2
    echo "[!] Then: sudo $0" >&2
fi
EOF
chmod 0755 "${STAGE}/yuneta/bin/install-yuneta-dev-deps.sh"

# --- Copy-certs helper (packages/templates, the same as the .deb's): root
# reads the keys of /etc/letsencrypt, yuneta writes /yuneta/store/certs ---
install -m 0755 "${YUNETAS_BASE}/packages/templates/copy-certs.sh" "${STAGE}/yuneta/store/certs/copy-certs.sh"

# --- sudoers (NOPASSWD) ---
cat > "${STAGE}/etc/sudoers.d/90-yuneta" <<'EOF'
# User rules for yuneta
yuneta ALL=(ALL) NOPASSWD:ALL
EOF
chmod 0440 "${STAGE}/etc/sudoers.d/90-yuneta"

# No file of the package with write for the group or for others: the trees
# copied above keep the modes of the build node, and up to 7.34.57 a build
# started by the agent wrote 0777 (nginx, which root runs)
find "${STAGE}" \( -type f -o -type d \) -perm /022 -exec chmod go-w {} +

#-----------------------------------------------------#
#   Write the .spec
#-----------------------------------------------------#
mkdir -p "${RPMTOP}/BUILD" "${RPMTOP}/RPMS" "${RPMTOP}/SOURCES" "${RPMTOP}/SPECS" "${RPMTOP}/SRPMS"

#
# The libraries of the web server: nginx is the one binary of the package that
# links the libraries of the system (OpenSSL, PCRE2, zlib, libcrypt), and
# "AutoReqProv: no" finds none. They are read from the binary that goes in the
# package, with the name that rpm gives to a library. Up to 7.44.0 the package
# did not name them.
#
webserver_requires() {  # binary
    local bin="$1" needed lib
    if ! needed="$(objdump -p "$bin" | awk '$1 == "NEEDED" { print $2 }')" || [ -z "$needed" ]; then
        echo "[-] Cannot read the libraries of $bin" >&2
        return 1
    fi
    for lib in $needed; do
        if [ "$lib" != "libc.so.6" ]; then
            echo "Requires:       ${lib}()(64bit)"
        fi
    done
}

WEBSERVER_REQUIRES=""
if [ -x "${STAGE}/yuneta/bin/nginx/sbin/nginx" ]; then
    if ! WEBSERVER_REQUIRES="$(webserver_requires "${STAGE}/yuneta/bin/nginx/sbin/nginx")"; then
        exit 2
    fi
    echo "[i] Libraries of the web server:"
    echo "${WEBSERVER_REQUIRES}"
fi

# Build the %files list from the stage (everything under /yuneta + /var/crash),
# with /etc config files tagged %config(noreplace) individually below.
cat > "${SPEC}" <<SPEC_EOF
# Ship pre-built (often static, unstripped) binaries untouched.
%global __os_install_post %{nil}
%global _build_id_links none
%global debug_package %{nil}
%define _staging ${STAGE}

Name:           ${PROJECT}
Version:        ${VERSION}
Release:        ${RELEASE}%{?dist}
Summary:        Yuneta's Agent

# Yuneta is MIT; the payload carries code of others: THIRD-PARTY-NOTICES
License:        MIT AND Apache-2.0 AND BSD-2-Clause AND BSD-3-Clause AND ISC AND LGPL-2.1-or-later AND MPL-2.0 AND X11 AND curl
URL:            https://yuneta.io
BuildArch:      ${ARCHITECTURE}
AutoReqProv:    no

Requires:       shadow-utils, rsync, rsyslog, chkconfig, initscripts, sudo, gdb
Requires:       logrotate
# cmp: without it copy-certs.sh takes every certificate for a new one, and
# the yunos reload them every 15 minutes. A minimal EL9 image has none
Requires:       diffutils
# The libraries of nginx (webserver_requires)
${WEBSERVER_REQUIRES}
# setpriv is in util-linux; logger, setsid and flock in util-linux-core,
# which util-linux requires (the scripts of the package drop to yuneta with
# setpriv and setsid, and copy-certs.sh logs with logger and locks with
# flock). A minimal EL9 image may carry util-linux-core alone.
Requires:       util-linux
Requires:       glibc-langpack-en, glibc-langpack-es
# semanage, so the bin_t rule of the files systemd execs is written into the
# policy (%post) and taken out (%postun): a chcon alone is lost on a relabel
Requires(post): (policycoreutils-python-utils if selinux-policy)
Requires(postun): (policycoreutils-python-utils if selinux-policy)
Recommends:     vim-enhanced, tree, pipx, fail2ban, net-tools, mlocate, curl, telnet, qrencode, librsvg2-tools, python3
# conntrack: firewalld applies the bans of fail2ban here, and they do not cut
# the connections that the address has open. yuneta-fail2ban does it with this
Recommends:     conntrack-tools
# cpio is for a deploy center: it takes the yuneta_agent out of each .rpm of
# a release with rpm2cpio (in rpm) | cpio. A .deb needs dpkg-deb (dpkg, in
# EPEL), which is not recommended: no deploy center runs on RHEL today.
Recommends:     cpio

%description
Yuneta Agent binaries, runtime directories, SysV service, certbot hooks
and helpers. Installs the complete Yuneta runtime under /yuneta and a
'yuneta' system user. RHEL/Rocky/Alma build of the same payload shipped
by the Debian .deb.

%install
rm -rf %{buildroot}
mkdir -p %{buildroot}
cp -a %{_staging}/. %{buildroot}/

%files
%defattr(-,root,root,-)
/yuneta
%dir /usr/share/licenses/${PROJECT}
%license /usr/share/licenses/${PROJECT}/LICENSE.txt
%license /usr/share/licenses/${PROJECT}/THIRD-PARTY-NOTICES
%dir /var/crash
/usr/lib/tmpfiles.d/yuneta-crash.conf
%dir /etc/yuneta
%config(noreplace) /etc/profile.d/yuneta.sh
%config(noreplace) /etc/sysctl.d/99-yuneta-core.conf
%config(noreplace) /etc/security/limits.d/99-yuneta-core.conf
%attr(0440,root,root) %config(noreplace) /etc/sudoers.d/90-yuneta
%attr(0755,root,root) %config(noreplace) /etc/init.d/yuneta_agent
%config(noreplace) /etc/letsencrypt/renewal-hooks/deploy/reload-certs
%config(noreplace) /etc/logrotate.d/yuneta
/usr/lib/systemd/system/yuneta-webserver.service
/usr/lib/systemd/system/yuneta_agent.service
/usr/lib/systemd/system/yuneta_agent22.service
%dir /usr/libexec/yuneta
%attr(0755,root,root) /usr/libexec/yuneta/yuneta-node-uuid
%attr(0755,root,root) /usr/libexec/yuneta/yuneta-agent-cert
%attr(0755,root,root) /usr/libexec/yuneta/yuneta-node-label
%attr(0755,root,root) /usr/libexec/yuneta/yuneta-label-print
%attr(0755,root,root) /usr/libexec/yuneta/install-package
%attr(0755,root,root) /usr/libexec/yuneta/yuneta-webserver
%attr(0755,root,root) /usr/libexec/yuneta/node-certs
%attr(0755,root,root) /usr/libexec/yuneta/yuneta-fail2ban
%attr(0755,root,root) /usr/libexec/yuneta/install-probe-ban-escalation.sh
%attr(0755,root,root) /usr/libexec/yuneta/make-fail2ban-log-readable.sh
# The agent's own pair, made on the node (yuneta-agent-cert): owned, never
# shipped, so that an upgrade from a package that shipped it does not erase
# the pair %post has just made (rpm erases the old package's files AFTER it)
%ghost %attr(0644,yuneta,yuneta) /yuneta/agent/certs/yuneta_agent.crt
%ghost %attr(0640,yuneta,yuneta) /yuneta/agent/certs/yuneta_agent.key
/yuneta/bin/yuneta-webserver
%config(noreplace) /etc/fail2ban/filter.d/yuneta-nginx-probe.conf
%config(noreplace) /etc/fail2ban/jail.d/yuneta-nginx.conf
SPEC_EOF

if [ "${BUNDLED_AUTH_KEYS}" -eq 1 ]; then
    echo '%config(noreplace) /etc/yuneta/authorized_keys' >> "${SPEC}"
fi

# ---- scriptlets ----
cat >> "${SPEC}" <<'SPEC_EOF'

%pre
#######################################################################
# %pre  ($1 == 1 install, $1 == 2 upgrade)
#
# Save the node's web server configuration before rpm touches it.
#
# Until 7.9.0 the package OWNED /yuneta/bin/nginx/conf/nginx.conf and
# overwrote it on every upgrade. 7.9.1 stopped shipping it — a file the
# package does not contain cannot be overwritten — but rpm ERASES files
# an upgrade no longer provides, so the very transition that fixes the
# overwrite would delete the operator's config instead. It did.
#
# Restored in %posttrans, NOT in %post: on an upgrade rpm runs the new
# %post BEFORE erasing the old package's files, so anything %post writes
# is wiped straight afterwards. %posttrans runs at the end of the whole
# transaction, which is the only hook that outlives the erase.
#######################################################################
set -u

# --- Refuse a node that builds from source, unless forced ---
#
# The package carries libraries, headers and binaries built on ANOTHER
# machine, and it lays them into the very tree `yunetas build` owns
# (outputs/, outputs_ext/). After that the tree is no longer self-consistent:
# fresh objects get linked against archives from a different glibc, and a
# STATIC link resolves those silently and corrupts the heap at run time --
# SIGABRT deep inside malloc, seconds after start, with nothing in any log to
# say why. That is the trap tools/cmake/libc_guard.cmake exists to catch.
#
# A refusal by default, not a warning: it has to be a decision somebody took,
# not something a `dnf install` did to a build node on its way past. First
# thing in %pre, before anything is saved or unpacked.
_yb=/yuneta/development/yunetas
if [ -d "${_yb}/kernel" ] && [ -e "${_yb}/.git" ]; then
    # Two ways to say yes, because `sudo` resets the environment: the variable
    # only survives as `sudo VAR=1 apt ...`, and the file survives anything.
    _forced=0
    if [ "${YUNETAS_FORCE_OVER_SOURCE:-0}" = "1" ]; then
        _forced=1
    fi
    if [ -e /etc/yuneta/allow-package-over-source ]; then
        _forced=1
    fi
    if [ "${_forced}" != "1" ]; then
        cat >&2 <<'WARN'

  =====================================================================
   REFUSED: this node builds Yuneta from source
  =====================================================================

   /yuneta/development/yunetas holds the sources (kernel/ and .git), so
   this node builds its own SDK. Installing the package here overwrites
   outputs/ and outputs_ext/ with artefacts built elsewhere, against a
   different glibc. What follows is not a build error: a static link
   takes them without complaining and the binary corrupts its heap at
   run time.

   If that is what you want, say so:

       sudo YUNETAS_FORCE_OVER_SOURCE=1 dnf install ./<package>.rpm

   (the variable BEFORE the command, after sudo -- sudo drops it
   otherwise), or make it stick for this node:

       sudo touch /etc/yuneta/allow-package-over-source

   and then REBUILD EVERYTHING on this node, in this order:

       cd /yuneta/development/yunetas
       source yunetas-env.sh
       cd kernel/c/linux-ext-libs && ./extrae.sh && ./configure-libs.sh
       cd /yuneta/development/yunetas
       yunetas init
       yunetas clean && yunetas build

   The external libraries come FIRST. Rebuilding only the SDK leaves the
   packaged externals in place, which is the same mismatch by a shorter
   road.

  =====================================================================

WARN
        exit 1
    fi
    cat >&2 <<'WARN'

  ---------------------------------------------------------------------
   FORCED: installing over a source tree
  ---------------------------------------------------------------------

   outputs/ and outputs_ext/ are being replaced with artefacts built on
   another machine. Until you rebuild, anything you compile here links
   against a foreign glibc and can corrupt its heap at run time.

   Rebuild everything, external libraries first:

       cd /yuneta/development/yunetas
       source yunetas-env.sh
       cd kernel/c/linux-ext-libs && ./extrae.sh && ./configure-libs.sh
       cd /yuneta/development/yunetas
       yunetas init
       yunetas clean && yunetas build

  ---------------------------------------------------------------------

WARN
fi

# --- Refuse a node that serves with openresty ---
#
# This package does not carry openresty: nginx is the only web server. The
# upgrade would remove the files of /yuneta/bin/openresty that an earlier
# package installed, and at the next restart of yuneta-webserver.service the
# node would serve with nginx and ITS configuration, the stock one on such
# a node: every site of the node down at once. So the operator moves the
# node to nginx first, and then upgrades. Up to 7.34.0 the node named its
# server in /etc/yuneta/webserver.
if [ -r /etc/yuneta/webserver ] \
        && [ "$(tr '[:upper:]' '[:lower:]' < /etc/yuneta/webserver | tr -d '[:space:]')" = "openresty" ]; then
    cat >&2 <<'WARN'

  =====================================================================
   REFUSED: this node serves with openresty
  =====================================================================

   /etc/yuneta/webserver says "openresty", and this package does not
   carry openresty any more: nginx is the only web server of Yuneta.
   The upgrade would remove the openresty binary, and at the next
   restart the node would serve the stock nginx configuration instead
   of its own.

   Move the node to nginx first, then install again:

       1. Copy the configuration of the node, nginx.conf and conf.d/,
          from /yuneta/bin/openresty/nginx/conf/ to
          /yuneta/bin/nginx/conf/, and remove its Lua directives.
       2. sudo /yuneta/bin/nginx/sbin/nginx -t
       3. echo nginx | sudo tee /etc/yuneta/webserver
       4. sudo systemctl restart yuneta-webserver.service

  =====================================================================

WARN
    exit 1
fi

# --- Stop the running agent so the upgrade actually takes ---
#
# This is what dpkg's prerm does, and rpm has no equivalent hook: %preun only
# stops on UNINSTALL ($1 == 0), and %post's `service yuneta_agent start` is a
# no-op against a process that is already running. So an rpm upgrade laid the
# new binary on disk and left the OLD process running on the unlinked inode --
# `readlink /proc/<pid>/exe` ending in " (deleted)" is the whole tell, and
# `rpm -q`, `--version` and the installer's own "yuneta_agent is running" all
# read the FILE and report success. 7.12.0 reached a node that way: the fix
# was installed and not running.
#
# Only the MAIN agent, never yuneta_agent22 -- the init script's stop_yunos()
# is deliberately asymmetric for the same reason (start brings up both, stop
# takes down one). The two agents exist so each can recover the other, and an
# upgrade that bounced both at once would throw that away for the seconds it
# matters most.
#
# The yunos are NOT affected: they outlive their agent and the new one adopts
# them back over the control channel (measured on five nodes -- same yunos,
# same PIDs, across the stop/start).
#
# $1 == 2 is an upgrade; on a fresh install ($1 == 1) there is nothing to stop.
if [ "$1" = "2" ]; then
    # found as its own --stop finds it, by the base name of its argv[0]:
    # `pgrep -x` alone also finds the SysV script, named yuneta_agent too,
    # whose argv[0] is its shell. Not by its executable (up to 7.30.17): it
    # reads "(deleted)" once replaced, is another path when /yuneta is a
    # symlink or the binary was renamed, and root cannot read it without
    # CAP_SYS_PTRACE -- the old agent was then left running, unsaid
    _running=0
    for _p in $(pgrep -x yuneta_agent 2>/dev/null); do
        _argv0="$(tr '\0' '\n' 2>/dev/null < "/proc/$_p/cmdline" | head -n 1)"
        if [ "${_argv0##*/}" = "yuneta_agent" ]; then
            _running=1
        fi
    done
    if [ -x /yuneta/agent/yuneta_agent ] && [ "$_running" = "1" ]; then
        echo "[pre] stopping yuneta_agent for the upgrade (yuneta_agent22 stays up)"
        runuser -u yuneta -- /yuneta/agent/yuneta_agent \
            --config-file=/yuneta/agent/yuneta_agent.json --stop >/dev/null 2>&1 \
            || su -s /bin/sh -c "/yuneta/agent/yuneta_agent --config-file=/yuneta/agent/yuneta_agent.json --stop" yuneta >/dev/null 2>&1 \
            || echo "[pre] WARNING: could not stop yuneta_agent; %post will start it and the OLD process may survive" >&2
    fi
fi

_conf="/yuneta/bin/nginx/conf"
if [ -f "${_conf}/nginx.conf" ]; then
    cp -a "${_conf}/nginx.conf" "${_conf}/nginx.conf.pkgsave"
    echo "[pre] saved ${_conf}/nginx.conf"
fi

exit 0

%post
#######################################################################
# %post  ($1 == 1 install, $1 == 2 upgrade)
#######################################################################
set -u

info() { echo "[post] $*"; }
warn() { echo "[post] WARNING: $*" >&2; }

# Create 'yuneta' login user if missing
YUNETA_CREATED=0
if ! id -u yuneta >/dev/null 2>&1; then
    YUNETA_CREATED=1
    info "Creating login user 'yuneta'…"
    useradd -m -d /home/yuneta -s /bin/bash -c "Yuneta User" yuneta || true
    passwd -l yuneta >/dev/null 2>&1 || true
else
    UID_NOW="$(id -u yuneta || echo 0)"
    if [ "$UID_NOW" -lt 1000 ]; then
        warn "'yuneta' exists with system UID ($UID_NOW < 1000). Keeping UID."
    fi
fi

install -d -o yuneta -g yuneta -m 0755 /home/yuneta || true

# The user of the web server (7.47.0+), before the web server starts below:
# no password, no shell, no sudo, no group but its own
/usr/libexec/yuneta/yuneta-webserver add-user \
    || warn "no user yuneta-web: the web server runs as yuneta"

# Add 'yuneta' to a broad set of system-access groups (missing ones skipped),
# when this script created the user, or when YUNETA_GROUPS gives a list. The
# groups of a user that was here before are the site's: up to 7.34.57 every
# upgrade put yuneta again in the groups that an administrator had taken it
# out of, and in docker (root by another name) when it came after the package.
# RHEL uses 'wheel' for sudo (not 'sudo'); the rest mirror the Debian list.
# Never name the list GROUPS: on RHEL /bin/sh is bash, where GROUPS cannot be
# assigned and expands to the gid of the caller. Up to 7.34.20 the loop below
# read it and ran `usermod -aG 0 yuneta`: yuneta in the group root, in none of
# these groups, and YUNETA_GROUPS ignored.
DEFAULT_GROUPS="adm,wheel,tty,dialout,cdrom,audio,video,plugdev,netdev,render,input,gpio,i2c,spi,uucp,wireshark,bluetooth,scanner,lp,kvm,libvirt,docker"
GROUP_LIST="${YUNETA_GROUPS:-}"
if [ -z "$GROUP_LIST" ] && [ "$YUNETA_CREATED" = "1" ]; then
    GROUP_LIST="$DEFAULT_GROUPS"
fi
if [ -z "$GROUP_LIST" ]; then
    info "The groups of 'yuneta' stay as they are (to add groups: YUNETA_GROUPS=<g1>,<g2>)."
fi
CREATE_MISSING="${YUNETA_CREATE_MISSING_GROUPS:-0}"

OLDIFS="$IFS"
IFS=','; set -f
for grp in $GROUP_LIST; do
    [ -z "$grp" ] && continue
    if getent group "$grp" >/dev/null 2>&1; then
        usermod -aG "$grp" yuneta || true
    else
        if [ "$CREATE_MISSING" = "1" ]; then
            groupadd "$grp" || true
            usermod -aG "$grp" yuneta || true
        fi
    fi
done
set +f; IFS="$OLDIFS"

# Transition: take yuneta out of the group root, where the GROUPS bug above
# put it up to 7.34.20. Nothing of Yuneta needs it, and on a site that takes
# sudo away from yuneta it is a privilege nobody asked for. Kept when the
# operator lists root in YUNETA_GROUPS.
case ",$GROUP_LIST," in
    *,root,*)
        ;;
    *)
        if getent group root | cut -d: -f4 | tr ',' '\n' | grep -qx yuneta; then
            if gpasswd -d yuneta root >/dev/null; then
                info "Removed 'yuneta' from the group root (a mistake of the packages up to 7.34.20)."
            else
                warn "Could not remove 'yuneta' from the group root: run 'gpasswd -d yuneta root'."
            fi
        fi
        ;;
esac

# Ensure agent configs exist without overwriting existing ones.
# Default node_owner is "none" (standalone node, no controlcenter); the
# agent only dials the controlcenter when node_owner != "none", so a fresh
# box stays quiet instead of looping on getaddrinfo() for an unresolvable
# URL. Operators WITH a controlcenter set YUNETA_OWNER=mycompany to swap it.
if [ ! -e /yuneta/agent/yuneta_agent.json ]; then
    if [ -e /yuneta/agent/yuneta_agent.json.sample ]; then
        install -o yuneta -g yuneta -m 0644 -T \
            /yuneta/agent/yuneta_agent.json.sample /yuneta/agent/yuneta_agent.json
    else
        printf '{"environment": {"node_owner": "none"}}\n' > /yuneta/agent/yuneta_agent.json
        chown yuneta:yuneta /yuneta/agent/yuneta_agent.json
        chmod 0644 /yuneta/agent/yuneta_agent.json
    fi
    if [ -n "${YUNETA_OWNER:-}" ]; then
        sed -i "s|\"node_owner\": \"none\"|\"node_owner\": \"${YUNETA_OWNER}\"|" \
            /yuneta/agent/yuneta_agent.json
        info "node_owner set to '${YUNETA_OWNER}' in yuneta_agent.json"
    fi
fi
if [ ! -e /yuneta/agent/yuneta_agent22.json ]; then
    if [ -e /yuneta/agent/yuneta_agent22.json.sample ]; then
        install -o yuneta -g yuneta -m 0644 -T \
            /yuneta/agent/yuneta_agent22.json.sample /yuneta/agent/yuneta_agent22.json
    else
        printf '{"environment": {"node_owner": "none"}}\n' > /yuneta/agent/yuneta_agent22.json
        chown yuneta:yuneta /yuneta/agent/yuneta_agent22.json
        chmod 0644 /yuneta/agent/yuneta_agent22.json
    fi
    if [ -n "${YUNETA_OWNER:-}" ]; then
        sed -i "s|\"node_owner\": \"none\"|\"node_owner\": \"${YUNETA_OWNER}\"|" \
            /yuneta/agent/yuneta_agent22.json
    fi
fi

# Locale: rely on glibc-langpack-{en,es} (Requires); set a default if unset.
if [ ! -s /etc/locale.conf ]; then
    echo 'LANG=en_US.UTF-8' > /etc/locale.conf || true
    info "Set LANG=en_US.UTF-8 in /etc/locale.conf"
fi

# Ownership/perms for Yuneta dirs
if [ -d /yuneta ]; then
    # All of it is of yuneta, but the logs and the temporary files of the web
    # server when it runs as yuneta-web: it runs until its restart below, and
    # a request that needs a temporary file failed in between.
    _web_uid="$(id -u yuneta-web 2>/dev/null)" || _web_uid=""
    if [ -z "$_web_uid" ]; then
        chown -R yuneta:yuneta /yuneta || true
    elif ! find /yuneta -ignore_readdir_race -user "$_web_uid" -prune -o \
            \( ! -user yuneta -o ! -group yuneta \) -execdir chown -h yuneta:yuneta {} +; then
        echo "WARNING: not every file of /yuneta was given to yuneta (the lines above say which)" >&2
    fi
    # Every directory setgid, and writable by the group when the group can
    # enter it: what is made below takes the group yuneta, and a user of that
    # group (the developer's own user on a development node) works in /yuneta
    # beside yuneta. A directory closed to the group stays closed, and no file
    # changes its mode. Run as yuneta: a link planted in /yuneta cannot send
    # the chmod to a directory outside it.
    # The logs of the web server stay closed to the group (g-w): logrotate
    # rotates them as root with no 'su' (/etc/logrotate.d/yuneta), and it
    # skips every log whose directory a group other than root can write.
    # 7.34.6 gave them g+w; this takes it away again.
    # The keys stay closed to every group: the web server opens the ones of
    # its vhosts to yuneta-web when it starts.
    if ! runuser -u yuneta -- find /yuneta ! -user yuneta -prune -o -type d \( \
            \( -path /yuneta/bin/nginx/logs -o -path /yuneta/bin/openresty/nginx/logs \) \
                -exec chmod g+s,g-w {} + \
            -o -path /yuneta/store/certs/private -exec chmod g-rwxs,o= {} + \
            -o -perm -g=x -exec chmod g+ws {} + \
            -o -exec chmod g+s {} + \); then
        warn "cannot set the group bits (g+s, g+w) of every directory of /yuneta"
    fi
fi

# Node uuid: from the hardware, before an agent reads it. --installing: in a
# container nothing is stored, this may be the build of an image; it exits 3
# when no uuid is stored, and then the agents are not started without systemd
# (below): their start would store one in the image.
UUID_DEFERRED=0
if [ -x /usr/libexec/yuneta/yuneta-node-uuid ]; then
    _uuid_rc=0
    /usr/libexec/yuneta/yuneta-node-uuid ensure --installing || _uuid_rc=$?
    case "$_uuid_rc" in
        0)
            ;;
        3)
            UUID_DEFERRED=1
            ;;
        *)
            warn "yuneta-node-uuid failed: the node keeps the uuid it had"
            ;;
    esac
fi

# This node's own agent certificate (7.30.6+): made here when there is none, or
# when it is the one published with Yuneta up to 7.30.5. Not when the uuid was
# deferred (the build of an image): a key made in it would be every
# container's; the agent's first start makes it (the unit's ExecStartPre).
if [ -x /usr/libexec/yuneta/yuneta-agent-cert ] && [ "$UUID_DEFERRED" != "1" ]; then
    /usr/libexec/yuneta/yuneta-agent-cert ensure \
        || warn "yuneta-agent-cert failed: the agent keeps the certificate it had"
    # The key its control center will see (7.31.12+): to compare with the key
    # the node presents there (list-nodes) before accept-node, with no SSH.
    _node_key="$(/usr/libexec/yuneta/yuneta-agent-cert key 2>/dev/null)" || _node_key=""
    if [ -n "$_node_key" ]; then
        info "This node for its control center: $_node_key"
    fi
fi
if [ -d /yuneta/store/certs ]; then
    chmod 0755 /yuneta/store/certs || true
fi
if [ -d /yuneta/store/certs/private ]; then
    chmod 0700 /yuneta/store/certs/private || true
fi
if [ -d /var/crash ]; then
    chmod 0775 /var/crash || true
    chown root:yuneta /var/crash || true
fi
# Re-assert it now, and let systemd-tmpfiles do it again on every boot: the
# directory is shared with kdump, which resets it back to root:root 0755.
if command -v systemd-tmpfiles >/dev/null 2>&1; then
    systemd-tmpfiles --create /usr/lib/tmpfiles.d/yuneta-crash.conf >/dev/null 2>&1 || true
fi

# Apply kernel settings (includes kernel.io_uring_disabled=0 — Yuneta needs it)
if command -v sysctl >/dev/null 2>&1; then
    sysctl --system >/dev/null 2>&1 || true
fi

# SSH authorized_keys for 'yuneta' (if bundled)
if [ -s /etc/yuneta/authorized_keys ]; then
    umask 077
    install -d -o yuneta -g yuneta -m 0700 /home/yuneta/.ssh || true
    install -m 0600 "/etc/yuneta/authorized_keys" "/home/yuneta/.ssh/authorized_keys"
    chown yuneta:yuneta "/home/yuneta/.ssh/authorized_keys"
fi

# Ensure rsyslog (classic /var/log/messages)
if command -v systemctl >/dev/null 2>&1; then
    systemctl enable --now rsyslog >/dev/null 2>&1 || true
fi

# The bundled nginx falls back to its compiled-default group 'nogroup', which
# exists on Debian but NOT on RHEL — without it nginx aborts at startup with
# `getgrnam("nogroup") failed`. Create it before the service starts (RHEL-only;
# harmless if it already exists).
if ! getent group nogroup >/dev/null 2>&1; then
    groupadd nogroup >/dev/null 2>&1 || true
fi

# Open the ports this node serves, when a firewall is in the picture.
#
#   fail2ban (a weak dep) pulls fail2ban-firewalld, which pulls firewalld,
#   whose scriptlet ENABLES it. firewalld is not started during the
#   transaction, so a fresh node works right now and would start refusing
#   connections at the first reboot — exactly what this installer recommends
#   doing. Nothing else in the package touches the firewall, so open what we
#   actually serve:
#       1993/tcp   the agent's external control plane (wss://0.0.0.0:1993)
#       80,443/tcp the bundled web server
#   1991 is loopback-only and needs nothing; the outbound side (1994/1995) is
#   not filtered by the default zone. An operator who moved these ports in
#   /yuneta/agent/yuneta_agent.json has to open the new ones by hand — say so
#   rather than pretend the defaults are the whole story.
YUNETA_FW_PORTS="1993/tcp 80/tcp 443/tcp"
if command -v firewall-cmd >/dev/null 2>&1; then
    YUNETA_FW_RC=0
    YUNETA_FW_HOW=""
    if systemctl is-active --quiet firewalld 2>/dev/null; then
        for p in $YUNETA_FW_PORTS; do
            firewall-cmd --permanent --add-port="$p" >/dev/null 2>&1 || YUNETA_FW_RC=1
        done
        firewall-cmd --reload >/dev/null 2>&1 || YUNETA_FW_RC=1
        YUNETA_FW_HOW="live"
    elif command -v firewall-offline-cmd >/dev/null 2>&1; then
        # firewalld is installed and enabled but not running yet: the offline
        # tool writes the same permanent config, so the rules are in place when
        # it comes up at the next boot.
        for p in $YUNETA_FW_PORTS; do
            firewall-offline-cmd --add-port="$p" >/dev/null 2>&1 || YUNETA_FW_RC=1
        done
        YUNETA_FW_HOW="offline"
    else
        YUNETA_FW_RC=1
    fi
    if [ "$YUNETA_FW_RC" = "0" ]; then
        # Name the branch and the matching verify command. Saying only "opened"
        # sends the operator to `firewall-cmd --list-ports`, which talks to the
        # DAEMON: with firewalld enabled-but-not-started that answers "FirewallD
        # is not running" and reads as a failure when nothing failed.
        if [ "$YUNETA_FW_HOW" = "live" ]; then
            echo "[post] firewalld: opened ${YUNETA_FW_PORTS} (default zone, applied now)."
            echo "[post]            verify: firewall-cmd --list-ports"
        else
            echo "[post] firewalld: wrote ${YUNETA_FW_PORTS} to the permanent config"
            echo "[post]            (default zone). firewalld is not running yet, so"
            echo "[post]            these take effect when it starts."
            echo "[post]            verify: firewall-offline-cmd --list-ports"
        fi
    else
        echo "[post] WARNING: could not open ${YUNETA_FW_PORTS} in firewalld." >&2
        echo "[post]          Open them by hand or the agent becomes unreachable" >&2
        echo "[post]          once firewalld starts: firewall-cmd --permanent" >&2
        echo "[post]          --add-port=1993/tcp && firewall-cmd --reload" >&2
    fi
fi

# Install + enable the SysV service
if [ ! -x /etc/init.d/yuneta_agent ] && [ -x /yuneta/agent/service/yuneta_agent ]; then
    install -m 0755 /yuneta/agent/service/yuneta_agent /etc/init.d/yuneta_agent
fi
if command -v chkconfig >/dev/null 2>&1 && [ -e /etc/init.d/yuneta_agent ]; then
    chkconfig --add yuneta_agent >/dev/null 2>&1 || true
    chkconfig yuneta_agent on    >/dev/null 2>&1 || true
fi

# --- SELinux: systemd cannot exec a default_t file ---
#
# /yuneta is outside the policy, so everything under it is labelled default_t.
# The SysV script could exec that, because initrc_t may; systemd cannot. The
# unit died with 203/EXEC -- "Failed to locate executable
# /yuneta/bin/yuneta-webserver: Permission denied" -- and the node served
# nothing at all until the label was fixed. Measured on a Rocky 9 test node
# with 7.10.0-2, which had been up for two and a half hours with no web.
#
# Only the files systemd execs need it: the web server's wrapper (up to
# 7.34.47; since then the unit runs /usr/libexec/yuneta/yuneta-webserver,
# bin_t by the policy, and the rule stays for the wrapper), the two
# agents since they run in units of their own (7.25.22), and restart-yuneta,
# which the certbot hook runs in a transient unit (systemd-run, after
# 7.31.29: without bin_t it died with the same 203/EXEC). What they exec in
# turn -- nginx, the yunos -- is reached from their own domain
# and was never the problem. 7.25.22-1 labelled only the wrapper: on
# a Rocky 9 test node the agent's unit died the same way (203/EXEC, "avc:
# denied { execute } ... scontext=init_t tcontext=default_t"), and %post left
# the node with agent22 alone, outside its unit.
#
# The rules: ONE semanage to read the local ones and at most ONE import for
# the missing (each semanage loads the whole policy, seconds each; up to
# 7.31.29 it was up to 8 calls per install). An import that fails falls
# back to one call per file, as before. One restorecon for all. Before
# that, ONE matchpathcon (milliseconds) asks what the policy gives the
# files: on an upgrade with the rules in place it is bin_t for all of them,
# and no semanage runs. Without matchpathcon, the semanage path, as before.
#
_yuneta_bin_t="/yuneta/bin/yuneta-webserver /yuneta/agent/yuneta_agent /yuneta/agent/yuneta_agent22 /yuneta/bin/restart-yuneta"
if command -v selinuxenabled >/dev/null 2>&1 && selinuxenabled; then
    _rules_in_place=0
    if command -v matchpathcon >/dev/null 2>&1; then
        _want=0
        for _exe in $_yuneta_bin_t; do
            _want=$((_want + 1))
        done
        _have="$(matchpathcon -n $_yuneta_bin_t 2>/dev/null | grep -c ':bin_t:')"
        if [ "$_have" = "$_want" ]; then
            _rules_in_place=1
        fi
    fi
    if [ "$_rules_in_place" -eq 0 ] && command -v semanage >/dev/null 2>&1; then
        _local="$(semanage fcontext -l -C 2>/dev/null)" || _local=""
        _import=""
        for _exe in $_yuneta_bin_t; do
            if printf '%s\n' "$_local" | awk -v p="$_exe" '$1 == p && /:bin_t:/ {found = 1} END {exit !found}'; then
                continue
            fi
            if printf '%s\n' "$_local" | awk -v p="$_exe" '$1 == p {found = 1} END {exit !found}'; then
                _import="${_import}fcontext -m -t bin_t ${_exe}
"
            else
                _import="${_import}fcontext -a -t bin_t ${_exe}
"
            fi
        done
        if [ -n "$_import" ] && ! printf '%s' "$_import" | semanage import >/dev/null 2>&1; then
            for _exe in $_yuneta_bin_t; do
                semanage fcontext -a -t bin_t "$_exe" >/dev/null 2>&1 ||
                semanage fcontext -m -t bin_t "$_exe" >/dev/null 2>&1 || true
            done
        fi
    fi
    if command -v restorecon >/dev/null 2>&1; then
        restorecon -F $_yuneta_bin_t >/dev/null 2>&1 || true
    fi
    for _exe in $_yuneta_bin_t; do
        #
        # Fallback for a node without the policy tools (the package requires
        # them where selinux-policy is installed, so this is a node that
        # forced the install): right now, lost on a full relabel. A label
        # that may not survive beats a node that does not serve, or has no
        # agent. Said, so the operator knows.
        #
        if [ "$(stat -c %C "$_exe" 2>/dev/null | cut -d: -f3)" != "bin_t" ]; then
            chcon -t bin_t "$_exe" >/dev/null 2>&1 || true
            echo "[Yuneta] WARNING: $_exe labelled bin_t with chcon only (no semanage):" \
                "a relabel or restorecon takes the label away, and its unit fails with 203/EXEC." \
                "Install policycoreutils-python-utils and reinstall the package." >&2
        fi
    done
fi

# --- hand the web server over to its own unit ---
#
# TRANSITION, and it is the part that has to be right: before this version
# /etc/init.d/yuneta_agent started the web server itself and let it daemonize,
# so on upgrade there is a master holding :80 and :443 that the unit knows
# nothing about. Ask it to finish first, then start the unit -- otherwise
# ExecStart dies with "Address already in use" and the node keeps serving from
# a process nobody owns, which is the bug this unit exists to end.
#
# It is a short interruption of the node's web server, at upgrade only.
#
# A FIRST install has no nginx.conf yet: the package does not carry it (it is
# the node's), and %posttrans seeds it from nginx.conf.default. So the unit is
# only enabled here, and %posttrans starts it. Up to 7.34.9 it was started here
# with no configuration: nginx died, the WARNING below fired, and whether the
# unit's restart (every 2 s, 5 tries in 10 s) came after %posttrans decided if
# the node served web.
if command -v systemctl >/dev/null 2>&1 && [ ! -e /yuneta/bin/nginx/conf/nginx.conf ]; then
    systemctl daemon-reload >/dev/null 2>&1 || true
    systemctl enable yuneta-webserver.service >/dev/null 2>&1 || true
    info "yuneta-webserver.service starts at the end of the transaction, when nginx.conf exists"
elif command -v systemctl >/dev/null 2>&1; then
    systemctl daemon-reload >/dev/null 2>&1 || true
    # A server started the old way never had its logs/ of yuneta-web. With
    # that owner root does not run nginx here: it opens logs/error.log and
    # signals the pid of logs/nginx.pid, whatever yuneta-web left there.
    if ! systemctl is-active --quiet yuneta-webserver.service &&
            [ "$(stat -c %U /yuneta/bin/nginx/logs 2>/dev/null)" != "yuneta-web" ]; then
        # 'quit' is the GRACEFUL shutdown: it waits for the requests in
        # flight, and on a node with long-lived connections -- websockets --
        # that wait does not end. Twenty seconds was not enough on artgins,
        # the old master kept the ports, and the unit went into a restart
        # loop that failed to bind 17 times. So: ask nicely, wait, and then
        # stop it for real.
        /yuneta/bin/yuneta-webserver quit >/dev/null 2>&1 || true
        i=0
        while [ "$i" -lt 20 ]; do
            if ! pidof nginx >/dev/null 2>&1; then
                break
            fi
            sleep 1
            i=$((i+1))
        done
        if pidof nginx >/dev/null 2>&1; then
            /yuneta/bin/yuneta-webserver stop >/dev/null 2>&1 || true
            i=0
            while [ "$i" -lt 10 ]; do
                if ! pidof nginx >/dev/null 2>&1; then
                    break
                fi
                sleep 1
                i=$((i+1))
            done
        fi
    fi
    systemctl enable yuneta-webserver.service >/dev/null 2>&1 || true
    systemctl restart yuneta-webserver.service >/dev/null 2>&1 || true
    if ! systemctl is-active --quiet yuneta-webserver.service; then
        warn "yuneta-webserver.service did NOT start - the node is not serving web. Diagnose: systemctl status yuneta-webserver.service ; journalctl -xeu yuneta-webserver.service ; ls -Z /usr/libexec/yuneta/yuneta-webserver (203/EXEC means SELinux refused the label, see above)"
    fi
fi

# --- can the web server run on this node? ---
#
# Its unit does not say it here: Type=exec is "active" as soon as its script
# runs, so a nginx that cannot load its libraries passed the question above,
# and the install ended without a word (Ubuntu 26.10 with the .deb, up to
# 7.44.0).
#
# nginx is a file that yuneta can write, so it runs as yuneta and cannot hold
# this script or its terminal: a session of its own (setsid), a limit of time
# that root keeps (timeout outside setpriv), and its output in a file of 32 KB
# at most, because a process that it leaves would keep a pipe open. Only its
# printable text is said, with no backslash: the echo of dash reads \033.
if [ -x /yuneta/bin/nginx/sbin/nginx ]; then
    _web_rc=0
    _web_file="$(mktemp)" || _web_file="/dev/null"
    (
        ulimit -f 64
        exec timeout -k 2 10 setsid -w \
            setpriv --reuid=yuneta --regid=yuneta --init-groups --reset-env -- \
            /yuneta/bin/nginx/sbin/nginx -v
    ) > "$_web_file" 2>&1 < /dev/null || _web_rc=$?
    if [ "$_web_rc" -ne 0 ]; then
        _web_out="$(head -c 500 "$_web_file" | tr '\n' ' ' | tr -cd '[:print:]' | tr -d '\\' | sed 's, *$,,')"
        _web_out="${_web_out:-exit code ${_web_rc}}"
        warn "the web server cannot run on this node, which serves NO web: ${_web_out}"
        warn "the agents do not need it. See https://doc.yuneta.io/installation#package-web-server"
    fi
    if [ "$_web_file" != "/dev/null" ]; then
        rm -f "$_web_file"
    fi
fi

# Start the service (install and upgrade) — HONESTLY.
#
#   RPM treats a %post failure as non-fatal: the files are installed, so the
#   transaction is reported "Complete" no matter what happens here. A bare
#   `service start || true` therefore hid a failed agent behind a green
#   install. Instead: only start when io_uring is actually usable, capture the
#   real result, and tell the operator plainly when the agent is NOT running.
YUNETA_STARTED=0
YUNETA_START_MSG=""

# Re-read the EFFECTIVE io_uring state after the sysctl --system above.
# yev_loop is io_uring-based; if the kernel keeps it disabled the agent will
# abort, so do not even try (and do not pretend it started).
IOURING_NOW="$(sysctl -n kernel.io_uring_disabled 2>/dev/null || echo 0)"
if [ "$IOURING_NOW" != "0" ]; then
    YUNETA_START_MSG="io_uring is disabled (kernel.io_uring_disabled=$IOURING_NOW); agent NOT started. Enable it (sudo sysctl -w kernel.io_uring_disabled=0, or reboot) then: sudo service yuneta_agent start"
else
    #   Under systemd the agents run in their units, RESTARTED, not started:
    #   %pre stopped the agent behind the generated unit's back, which stays
    #   "active (exited)", and a start of an active unit does nothing. The
    #   main agent first, and agent22 only once it runs: never both down.
    #   An agent running OUTSIDE its unit (the SysV script started it, or a
    #   hand-run --start; the unit has no main pid, though it may say "active
    #   (exited)") is stopped first with its own --stop: a unit started
    #   beside it would find it running and leave, and systemd would then run
    #   the unit's ExecStop. Then the unit is (re)started.
    #   "Once it runs" means once the main agent ANSWERS a command: the units
    #   are Type=forking, so `systemctl restart` succeeds when the process
    #   has forked, not when the agent works. A main agent that starts and
    #   then dies, or never answers, leaves agent22 running its old binary:
    #   the way into the node, to install a package that fixes it. An agent22
    #   that does not run has nothing to keep, and is started even then.
    _agent_outside_unit() {
        # found as its own --stop finds it, by the base name of its argv[0]:
        # `pgrep -x` alone also finds the SysV script (named yuneta_agent too,
        # whose argv[0] is its shell); its executable reads "(deleted)" here,
        # and may be renamed, behind a symlink, or unreadable without
        # CAP_SYS_PTRACE
        for _p in $(pgrep -x "$1" 2>/dev/null); do
            _argv0="$(tr '\0' '\n' 2>/dev/null < "/proc/$_p/cmdline" | head -n 1)"
            if [ "${_argv0##*/}" = "$1" ]; then
                return 0
            fi
        done
        return 1
    }
    _agent_runs() {
        if [ "$(systemctl show -p MainPID --value "${1}.service")" != "0" ]; then
            return 0
        fi
        _agent_outside_unit "$1"
    }
    _agent_into_its_unit() {
        _a="$1"
        if [ "$(systemctl show -p MainPID --value "${_a}.service")" = "0" ] && _agent_outside_unit "$_a"; then
            su -s /bin/sh -c "/yuneta/agent/${_a} --config-file=/yuneta/agent/${_a}.json --stop" yuneta >/dev/null 2>&1 || true
            sleep 2
        fi
        systemctl restart "${_a}.service"
    }
    #   The check of `yunetas restart-agents`: '*list-realms' on the local
    #   url of the main agent, for up to 60 s. A ycommand with no agent to
    #   talk to retries for ever, so each try has its own timeout. The clock
    #   is /proc/uptime, which no change of the date moves.
    _main_agent_answers() {
        if [ ! -x /yuneta/bin/ycommand ]; then
            warn "/yuneta/bin/ycommand is not there: cannot tell whether yuneta_agent answers"
            return 1
        fi
        _deadline=$(( $(cut -d. -f1 /proc/uptime) + 60 ))
        while [ "$(cut -d. -f1 /proc/uptime)" -lt "$_deadline" ]; do
            if su -s /bin/sh -c "timeout 10 /yuneta/bin/ycommand -c '*list-realms'" yuneta >/dev/null 2>&1; then
                return 0
            fi
            sleep 1
        done
        return 1
    }
    if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
        systemctl daemon-reload >/dev/null 2>&1 || true
        systemctl enable yuneta_agent.service yuneta_agent22.service >/dev/null 2>&1 || true
        if ! _agent_into_its_unit yuneta_agent; then
            YUNETA_STARTED=0
        elif ! _main_agent_answers; then
            YUNETA_STARTED=0
            YUNETA_START_MSG="yuneta_agent started but does not answer '*list-realms' on its local url in 60 s. Diagnose: journalctl -u yuneta_agent.service"
        else
            YUNETA_STARTED=1
        fi
        if [ "$YUNETA_STARTED" = "1" ]; then
            _agent_into_its_unit yuneta_agent22 \
                || warn "yuneta_agent22.service did not start: systemctl status yuneta_agent22"
        elif _agent_runs yuneta_agent22; then
            warn "yuneta_agent22 left as it was: it is the way into the node"
        else
            warn "yuneta_agent22 did not run: it is started, as a way into the node"
            _agent_into_its_unit yuneta_agent22 \
                || warn "yuneta_agent22.service did not start: systemctl status yuneta_agent22"
        fi
    elif [ "$UUID_DEFERRED" = "1" ]; then
        #   A container or chroot without systemd and no node uuid: this may be the
        #   build of an image, and the agents' start (the SysV script runs
        #   yuneta-node-uuid ensure, and node_uuid() writes one of its own)
        #   would store a uuid that every container of it claims.
        YUNETA_START_MSG="a container or chroot without systemd and no node uuid yet: the agents are NOT started by the install (this may be the build of an image). Start them there: /etc/init.d/yuneta_agent start"
    elif command -v service >/dev/null 2>&1; then
        service yuneta_agent start && YUNETA_STARTED=1 || YUNETA_STARTED=0
    elif [ -x /etc/init.d/yuneta_agent ]; then
        /etc/init.d/yuneta_agent start && YUNETA_STARTED=1 || YUNETA_STARTED=0
    fi
    if [ "$YUNETA_STARTED" != "1" ] && [ -z "$YUNETA_START_MSG" ]; then
        YUNETA_START_MSG="yuneta_agent FAILED to start. Diagnose: systemctl status yuneta_agent.service ; journalctl -xeu yuneta_agent.service ; getenforce (SELinux can deny io_uring to confined services)"
    fi
fi

# pam_limits.so is enabled by default in RHEL's system-auth; only append if
# genuinely missing (and the file is not an authselect-managed symlink).
for pam_file in /etc/pam.d/system-auth /etc/pam.d/password-auth; do
    if [ -f "$pam_file" ] && [ ! -L "$pam_file" ]; then
        if ! grep -q '^session[[:space:]]\+required[[:space:]]\+pam_limits\.so' "$pam_file"; then
            echo 'session required pam_limits.so' >> "$pam_file"
        fi
    fi
done

# --- Honest final status (the package files are always installed; this says
#     whether the AGENT is actually running) ---
if [ "$YUNETA_STARTED" = "1" ]; then
    info "yuneta_agent is running."
else
    warn "================================================================"
    warn "Yuneta files installed, but the AGENT IS NOT RUNNING, or does not answer:"
    warn "  ${YUNETA_START_MSG}"
    warn "================================================================"
fi

printf "\n[Yuneta] To install developer dependencies, run:\n" >&2
printf "    sudo /yuneta/bin/install-yuneta-dev-deps.sh\n" >&2
printf "    sudo /yuneta/bin/install-certbot.sh\n\n" >&2

exit 0

%preun
#######################################################################
# %preun  ($1 == 0 uninstall, $1 == 1 upgrade)
#######################################################################
set -u
if [ "$1" = "0" ]; then
    # The jails go while their filter is still here: a jail that is on with
    # no filter stops fail2ban whole
    if [ -x /usr/libexec/yuneta/yuneta-fail2ban ]; then
        timeout 120 /usr/libexec/yuneta/yuneta-fail2ban remove || true
    fi
    if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
        systemctl disable --now yuneta_agent.service yuneta_agent22.service >/dev/null 2>&1 || true
    fi
    if command -v service >/dev/null 2>&1; then
        service yuneta_agent stop || true
    else
        [ -x /etc/init.d/yuneta_agent ] && /etc/init.d/yuneta_agent stop || true
    fi
    if command -v systemctl >/dev/null 2>&1; then
        systemctl disable --now yuneta-webserver.service >/dev/null 2>&1 || true
    fi
    if command -v chkconfig >/dev/null 2>&1; then
        chkconfig --del yuneta_agent >/dev/null 2>&1 || true
    fi
fi
exit 0

%postun
#######################################################################
# %postun  ($1 == 0 uninstall, $1 == 1 upgrade)
#######################################################################
set -u
if [ "$1" = "0" ]; then
    # Full uninstall: drop the init script if it survived
    if [ -e /etc/init.d/yuneta_agent ]; then
        rm -f /etc/init.d/yuneta_agent || true
    fi
    # And the bin_t rules %post wrote into the policy
    if command -v semanage >/dev/null 2>&1; then
        _import=""
        for _exe in /yuneta/bin/yuneta-webserver /yuneta/agent/yuneta_agent /yuneta/agent/yuneta_agent22 /yuneta/bin/restart-yuneta; do
            _import="${_import}fcontext -d ${_exe}
"
        done
        # One import; a rule that is not there makes it fail: one per file then
        if ! printf '%s' "$_import" | semanage import >/dev/null 2>&1; then
            for _exe in /yuneta/bin/yuneta-webserver /yuneta/agent/yuneta_agent /yuneta/agent/yuneta_agent22 /yuneta/bin/restart-yuneta; do
                semanage fcontext -d "$_exe" >/dev/null 2>&1 || true
            done
        fi
    fi
fi
exit 0

%posttrans
#######################################################################
# %posttrans  (end of the whole transaction)
#
# The web server configuration belongs to the NODE, so the package does
# not carry it. This runs AFTER the old package's files have been erased
# — the only hook that does — which is what makes the restore below
# stick. Doing it in %post would write the file and then watch rpm
# delete it moments later.
#######################################################################
set -u

info() { echo "[posttrans] $*"; }
warn() { echo "[posttrans] WARNING: $*" >&2; }

_conf="/yuneta/bin/nginx/conf"
_conf_written=0
if [ -d "${_conf}" ]; then
    if [ ! -d "${_conf}/conf.d" ]; then
        mkdir -p "${_conf}/conf.d"
        chown yuneta:yuneta "${_conf}/conf.d" 2>/dev/null || true
    fi
    if [ ! -e "${_conf}/nginx.conf" ]; then
        if [ -e "${_conf}/nginx.conf.pkgsave" ]; then
            # rpm erased it as an obsolete package file (it was package-owned
            # until 7.9.0). Put the NODE's own config back — seeding the
            # stock default here would be the very overwrite this release
            # exists to stop.
            install -o yuneta -g yuneta -m 0644 -T \
                "${_conf}/nginx.conf.pkgsave" "${_conf}/nginx.conf"
            info "restored ${_conf}/nginx.conf from the pre-upgrade copy"
            _conf_written=1
        elif [ -e "${_conf}/nginx.conf.default" ]; then
            install -o yuneta -g yuneta -m 0644 -T \
                "${_conf}/nginx.conf.default" "${_conf}/nginx.conf"
            # A robot that asks for a file that is not there is a 404 of the
            # access log, not an error of the server: without this line each
            # one is an [error] too, and the daily report shows it as new.
            sed -i 's/^http {$/&\n    log_not_found  off;/' "${_conf}/nginx.conf"
            info "seeded ${_conf}/nginx.conf from nginx.conf.default"
            _conf_written=1
        else
            warn "no ${_conf}/nginx.conf and no default to seed it from"
        fi
    fi
fi

# --- start the web server of a first install ---
#
# %post only enabled the unit when there was no nginx.conf (a first install):
# nginx cannot start without it. Now it exists, so start the unit here. An
# upgrade does not come this way: %post restarted the unit with the node's
# configuration, and it is active.
if [ "${_conf_written}" -eq 1 ] && command -v systemctl >/dev/null 2>&1; then
    if ! systemctl is-active --quiet yuneta-webserver.service; then
        systemctl reset-failed yuneta-webserver.service >/dev/null 2>&1 || true
        systemctl start yuneta-webserver.service >/dev/null 2>&1 || true
        if systemctl is-active --quiet yuneta-webserver.service; then
            info "yuneta-webserver.service started"
        else
            warn "yuneta-webserver.service did NOT start - the node is not serving web. Diagnose: systemctl status yuneta-webserver.service ; journalctl -xeu yuneta-webserver.service ; ls -Z /usr/libexec/yuneta/yuneta-webserver (203/EXEC means SELinux refused the label)"
        fi
    fi
fi

# --- /etc/yuneta/webserver is not used any more ---
#
# It named the web server of the node when there were two, nginx and
# openresty (up to 7.34.0). The pre-install step refuses a node that names
# openresty, so the file that is left names nginx, the only server now.
# Remove it, and the copy that the pre-install step of earlier packages kept.
rm -f /etc/yuneta/webserver /etc/yuneta/webserver.pkgsave

exit 0

%transfiletriggerin -- /etc/fail2ban
#######################################################################
# %transfiletriggerin  (the end of a transaction that installs files in
# /etc/fail2ban: this package, or fail2ban installed after it)
#
# It runs one time, after %posttrans, when every package is in its place.
# rpm compares the prefix with directories only: the path of
# fail2ban-client here never matches. A failure of it never fails the
# install.
#######################################################################
set -u
_f2b_rc=0
if [ -x /usr/libexec/yuneta/yuneta-fail2ban ]; then
    timeout 300 /usr/libexec/yuneta/yuneta-fail2ban setup --installing </dev/null || _f2b_rc=$?
fi
if [ "$_f2b_rc" -ne 0 ]; then
    echo "[fail2ban] WARNING: fail2ban of this node is not right (see above). To see it: sudo /usr/libexec/yuneta/yuneta-fail2ban check" >&2
    logger -t yuneta_agent_rpm "WARNING: yuneta-fail2ban setup --installing exited with ${_f2b_rc}" || true
fi
exit 0
SPEC_EOF

#-----------------------------------------------------#
#   Build the RPM
#-----------------------------------------------------#
if ! command -v rpmbuild >/dev/null 2>&1; then
    echo "[-] rpmbuild not found. Install it: sudo dnf install rpm-build" >&2
    exit 3
fi

echo "[i] Running rpmbuild…"
rpmbuild -bb \
    --define "_topdir ${RPMTOP}" \
    --target "${ARCHITECTURE}" \
    "${SPEC}"

#-----------------------------------------------------#
#   Place final artifact in ./dist
#-----------------------------------------------------#
mkdir -p "${OUT_DIR}"
BUILT_RPM="$(find "${RPMTOP}/RPMS" -type f -name '*.rpm' | head -n1)"
if [ -z "${BUILT_RPM}" ]; then
    echo "[-] No .rpm produced under ${RPMTOP}/RPMS" >&2
    exit 4
fi
FINAL_RPM="${OUT_DIR}/$(basename "${BUILT_RPM}")"
cp -f "${BUILT_RPM}" "${FINAL_RPM}"

echo "[✓] Final package:"
echo "    ${FINAL_RPM}"
echo
echo "Inspect with:"
echo "    rpm -qlp '${FINAL_RPM}'"
echo "    rpm -qp --scripts '${FINAL_RPM}'"
echo "Install with:"
echo "    sudo dnf -y install '${FINAL_RPM}'"
