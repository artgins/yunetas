#!/usr/bin/env bash
#######################################################################
#               make-yuneta-agent-deb.sh
#######################################################################
# Build a .deb for Yuneta's Agent with SysV integration
#
# Usage:
#     ./make-yuneta-agent-deb.sh <project> <version> <release> <arch>
#
# Layout (relative to this script, which must live in yunetas/packages/):
#   - builds under: ./build/deb/<arch>/<project-version-release-arch>/
#   - outputs to:   ./dist/<project-version-release-arch>.deb
#
# Major features:
#   - Ships Yuneta agent binaries + runtime tree under /yuneta
#   - systemd units yuneta_agent.service + yuneta_agent22.service (and the
#     SysV init script at /etc/init.d/yuneta_agent, for other inits)
#   - Certbot deploy hook to copy-renewed certs + reload selected web server + restart Yuneta
#   - Helpers for installing dev deps and certbot (snap)
#   - Creates user 'yuneta' with login at /home/yuneta (if needed)
#   - Makes /var/log/syslog available via rsyslog
#
# Notes:
#   - Script must live in yunetas/packages/
#   - Builds under ./build/ and places the final .deb in ./dist
#   - Indentation is 4 spaces everywhere (as requested)
#   - The ssh keys that you put in `authorized_keys/authorized_keys` file,
#     they will be installed by the .deb in the user yuneta.
#######################################################################

set -euo pipefail
umask 022

# Resolve the script's real directory (yunetas/packages) to anchor relative paths.
# Works regardless of launch location (cron, make, symlink, different CWD).
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd -P)"

if [ "${1:-}" = "--help" ] || [ "$#" -lt 4 ]; then
    echo "Usage: $0 <project> <version> <release> <arch>"
    exit 1
fi

PROJECT="$1"; shift
VERSION="$1"; shift
RELEASE="$1"; shift
ARCHITECTURE="$1"; shift

PACKAGE="${PROJECT}-${VERSION}-${RELEASE}-${ARCHITECTURE}"
BASE_DEST="${SCRIPT_DIR}/build/deb/${ARCHITECTURE}"
WORKDIR="${BASE_DEST}/${PACKAGE}"
OUT_DIR="${SCRIPT_DIR}/dist"
BIN_DIR="/yuneta/bin"

echo "[i] Building package tree at: ${WORKDIR}"

#-----------------------------------------------------#
#   Get yunetas base path:
#   Resolve YUNETAS_BASE:
#       1) $YUNETAS_BASE if valid dir,
#       2) /yuneta/development/yunetas,
#       else fail.
#-----------------------------------------------------#
# If env is set but invalid, warn and ignore
if [[ -n "${YUNETAS_BASE:-}" && ! -d "$YUNETAS_BASE" ]]; then
    echo "Warning: YUNETAS_BASE is set to '$YUNETAS_BASE' but is not a directory. Falling back..." >&2
    unset YUNETAS_BASE
fi

if [[ -z "${YUNETAS_BASE:-}" ]]; then
    d="/yuneta/development/yunetas"
    if [[ -d "$d" ]]; then
        YUNETAS_BASE="$d"
    fi
fi

# Hard fail if still unset
if [[ -z "${YUNETAS_BASE:-}" ]]; then
    echo "Error: Could not determine YUNETAS_BASE. Set the env var or ensure /yuneta/development/yunetas exists." >&2
    exit 1
fi

echo "Using YUNETAS_BASE: $YUNETAS_BASE"

# Fresh workspace
rm -rf "${WORKDIR}"
mkdir -p "${WORKDIR}/DEBIAN"
mkdir -p "${WORKDIR}/etc/profile.d"
mkdir -p "${WORKDIR}/etc/sudoers.d"
mkdir -p "${WORKDIR}/etc/init.d"                           # ship the init script
mkdir -p "${WORKDIR}/etc/letsencrypt/renewal-hooks/deploy" # certbot deploy hook
mkdir -p "${WORKDIR}/yuneta/agent/service"                 # helper scripts live here
mkdir -p "${WORKDIR}/yuneta/agent"
mkdir -p "${WORKDIR}/yuneta/bin"
mkdir -p "${WORKDIR}/yuneta/gui"
mkdir -p "${WORKDIR}/yuneta/realms"
mkdir -p "${WORKDIR}/yuneta/repos"
mkdir -p "${WORKDIR}/yuneta/store/certs/private"           # private will be 0700 in postinst
mkdir -p "${WORKDIR}/yuneta/store/queues/gate_msgs2"
mkdir -p "${WORKDIR}/yuneta/share"
mkdir -p "${WORKDIR}/yuneta/development/yunetas/outputs"
mkdir -p "${WORKDIR}/yuneta/development/yunetas/outputs_ext"
mkdir -p "${WORKDIR}/yuneta/development/yunetas/tools/cmake"
mkdir -p "${WORKDIR}/yuneta/development/projects"
mkdir -p "${WORKDIR}/etc/yuneta"
mkdir -p "${WORKDIR}/var/crash"
mkdir -p "${WORKDIR}/etc/sysctl.d"
mkdir -p "${WORKDIR}/etc/security/limits.d"
mkdir -p "${WORKDIR}/etc/logrotate.d"
mkdir -p "${WORKDIR}/etc/fail2ban/filter.d"
mkdir -p "${WORKDIR}/etc/fail2ban/jail.d"

# --- Single-file utilities to include /yuneta/bin ---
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

# Copy single-file utilities with correct perms; verify existence
for BINARY in "${BINARIES[@]}"; do
    SRC="${BIN_DIR%/}/${BINARY}"
    if [ ! -x "${SRC}" ]; then
        echo "[-] Missing or non-executable binary: ${SRC}" >&2
        exit 2
    fi
    install -D -m 0755 "${SRC}" "${WORKDIR}/yuneta/bin/${BINARY}"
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

copy_tree "/yuneta/bin/ncurses"                 "${WORKDIR}/yuneta/bin"
copy_webserver_tree "/yuneta/bin/nginx"         "${WORKDIR}/yuneta/bin"
copy_tree "/yuneta/bin/skeletons"               "${WORKDIR}/yuneta/bin"
# Sparse SDK tree: same YUNETAS_BASE path as a full source checkout, so
# outputs/ lives at /yuneta/development/yunetas/outputs on EVERY node.
copy_tree "${YUNETAS_BASE}/outputs_ext"         "${WORKDIR}/yuneta/development/yunetas"
copy_tree "${YUNETAS_BASE}/outputs"             "${WORKDIR}/yuneta/development/yunetas"
copy_tree "${YUNETAS_BASE}/tools"               "${WORKDIR}/yuneta/development/yunetas"

#
#   The glibc stamp must ship: it is what stops a node from compiling its own
#   yunos against these archives under a different glibc, which links cleanly
#   and then corrupts the heap at run time. Written by the gobj-c build (see
#   tools/cmake/libc_guard.cmake); missing means the payload was not built
#   from a current SDK.
#
STAMP="${WORKDIR}/yuneta/development/yunetas/outputs/lib/yuneta_libc.stamp"
if [ ! -s "${STAMP}" ]; then
    echo "[-] Missing glibc stamp: ${STAMP}" >&2
    echo "    Rebuild the SDK (yunetas clean && yunetas build) before packaging." >&2
    exit 2
fi
echo "[i] Payload archives built against glibc $(cat "${STAMP}")"
install -D -m 0644 "${YUNETAS_BASE}/.config"    "${WORKDIR}/yuneta/development/yunetas/.config"

#
#   The licenses: Yuneta's (LICENSE.txt) and those of the code of others the
#   package carries (THIRD-PARTY-NOTICES: the external libraries in the static
#   binaries and outputs_ext/, nginx, glibc). Beside the SDK they
#   cover, and where Debian looks for them (/usr/share/doc/<package>/copyright).
#
for _notice in LICENSE.txt THIRD-PARTY-NOTICES; do
    if [ ! -s "${YUNETAS_BASE}/${_notice}" ]; then
        echo "[-] Missing ${YUNETAS_BASE}/${_notice}: the package must carry the licenses" >&2
        exit 2
    fi
    install -D -m 0644 "${YUNETAS_BASE}/${_notice}" "${WORKDIR}/yuneta/development/yunetas/${_notice}"
done
install -D -m 0644 "${YUNETAS_BASE}/LICENSE.txt"          "${WORKDIR}/usr/share/doc/${PROJECT}/copyright"
install -D -m 0644 "${YUNETAS_BASE}/THIRD-PARTY-NOTICES"  "${WORKDIR}/usr/share/doc/${PROJECT}/THIRD-PARTY-NOTICES"

# Strip the lab programs from the payload: the load generators (stress_*)
# have no place on a production node, and the benchmarks (perf_*, and
# static_binary_test) have a package of their own, yuneta-perf
# (packages/make-yuneta-perf.sh). Up to 7.37.1 they went in this one, 470 MB
# of the disk of each node.
rm -f "${WORKDIR}"/yuneta/development/yunetas/outputs/yunos/stress_* \
      "${WORKDIR}"/yuneta/development/yunetas/outputs/bin/stress_* \
      "${WORKDIR}"/yuneta/development/yunetas/outputs/bin/perf_* \
      "${WORKDIR}"/yuneta/development/yunetas/outputs/bin/static_binary_test

#
#   The web server configuration belongs to the NODE, not to the builder.
#
#   copy_webserver_tree ships /yuneta/bin/nginx whole but for its runtime
#   state, so without this the package carried the BUILD machine's
#   nginx.conf and conf.d/ vhosts — and since
#   neither lives under /etc, where the conffiles are declared, dpkg
#   overwrote the node's own configuration on every upgrade, silently.
#
#   Stripping them from the payload is what makes that impossible: a file
#   the package does not contain cannot be replaced. The pristine
#   nginx.conf.default (shipped by the nginx build itself) stays, and
#   postinst seeds nginx.conf from it only when there is none.
#
#   The rest of conf/ belongs to the node as well, and on a machine that
#   serves something it holds more than nginx.conf: copies of it
#   (nginx.conf.bak, an operator's nginx.conf.<name>, the nginx.conf.pkgsave
#   of the last upgrade), and files of its own that nginx.conf includes. Up
#   to 7.32.6 they all went into the package. A nginx.conf.pkgsave in the
#   payload is worse than a leak: on a node with no nginx.conf, the postinst
#   restores it instead of seeding nginx.conf.default. So conf/ keeps only
#   what the nginx build installs there: each *.default, the file of each
#   *.default but nginx.conf, and the charset maps. And sbin/ loses the
#   nginx.old that nginx's `make install` keeps.
#
_conf="${WORKDIR}/yuneta/bin/nginx/conf"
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
    rm -f "${WORKDIR}/yuneta/bin/nginx/sbin/"*.old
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
keep_sdk_outputs "${WORKDIR}/yuneta/development/yunetas"

# The caches that running the python tools of tools/ leaves on the build
# machine: bytecode of its python, of no use on another node.
if [ -d "${WORKDIR}/yuneta/development/yunetas/tools" ]; then
    find "${WORKDIR}/yuneta/development/yunetas/tools" -name __pycache__ -type d -prune -exec rm -rf {} +
fi


# --- Optional: bundle SSH public key(s) for user 'yuneta' ---
# Two ways to provide keys (env var wins):
#   - YUNETA_AUTHORIZED_KEYS=/path/to/authorized_keys  (preferred)
#   - ${SCRIPT_DIR}/authorized_keys/authorized_keys     (legacy, kept
#     for backwards-compat with project-level builds)
# The public framework .deb sets neither: no SSH keys bundled.
YUNETA_AUTH_KEYS_FILE="${YUNETA_AUTHORIZED_KEYS:-${SCRIPT_DIR}/authorized_keys/authorized_keys}"
if [ -f "${YUNETA_AUTH_KEYS_FILE}" ]; then
    echo "[i] Bundling authorized_keys from ${YUNETA_AUTH_KEYS_FILE}"
    install -D -m 0644 "${YUNETA_AUTH_KEYS_FILE}" "${WORKDIR}/etc/yuneta/authorized_keys"
fi

# --- Copy yuneta_agent binaries (required) and create default config samples ---
# Binaries are pre-built into /yuneta/agent/ by `yunetas build`.
# Config samples are generic templates committed to the repo (no JWTs,
# no project-specific authz roles or jwks, owner placeholder is "owner").
# Project-level packaging that needs a populated config can either
# overlay /yuneta/agent/*.json on top of the .deb postinst, or wrap
# this script with its own templates.
AGENT_SRC_1="/yuneta/agent/yuneta_agent"
AGENT_SRC_2="/yuneta/agent/yuneta_agent22"
AGENT_SRC_4="/yuneta/agent/yuneta_agent44"
AGENT_JSON_1="${YUNETAS_BASE}/packages/templates/yuneta_agent.json.sample"
AGENT_JSON_2="${YUNETAS_BASE}/packages/templates/yuneta_agent22.json.sample"

if [ ! -x "${AGENT_SRC_1}" ]; then
    echo "[-] Missing or non-executable: ${AGENT_SRC_1}" >&2
    exit 2
fi
if [ ! -x "${AGENT_SRC_2}" ]; then
    echo "[-] Missing or non-executable: ${AGENT_SRC_2}" >&2
    exit 2
fi
if [ ! -x "${AGENT_SRC_4}" ]; then
    echo "[-] Missing or non-executable: ${AGENT_SRC_4}" >&2
    exit 2
fi

install -D -m 0755 "${AGENT_SRC_1}" "${WORKDIR}/yuneta/agent/yuneta_agent"
install -D -m 0755 "${AGENT_SRC_2}" "${WORKDIR}/yuneta/agent/yuneta_agent22"
install -D -m 0755 "${AGENT_SRC_4}" "${WORKDIR}/yuneta/agent/yuneta_agent44"

# Create default JSON samples (real files are created in postinst only if missing)
install -D -m 0644 "${AGENT_JSON_1}" "${WORKDIR}/yuneta/agent/yuneta_agent.json.sample"
install -D -m 0644 "${AGENT_JSON_2}" "${WORKDIR}/yuneta/agent/yuneta_agent22.json.sample"

# --- The agent's certs: the controlcenter's certificate, nothing else ---
# The agent's own pair (yuneta_agent.{crt,key}) is made ON the node by
# yuneta-agent-cert (postinst, the unit's ExecStartPre): up to 7.30.5 the
# build machine's /yuneta/agent/certs went in, the same key on every node.
install -D -m 0644 "${YUNETAS_BASE}/yunos/c/yuno_agent/certs/controlcenter.crt" \
    "${WORKDIR}/yuneta/agent/certs/controlcenter.crt"

# --- Certs validator (installed into /yuneta/bin, scans current dir by default) ---
cat > "${WORKDIR}/yuneta/bin/check-certs-validity.sh" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# check-certs-validity.sh
# Recursively list *.crt and show subject, dates, and expiry status.
#
# Usage:
#     check-certs-validity.sh                # scans . (current directory)
#     check-certs-validity.sh <path> [...]   # each path can be a dir or a file
#######################################################################
set -euo pipefail

OPENSSL="$(command -v openssl || true)"
if [ -z "${OPENSSL}" ]; then
    echo "openssl not found in PATH" >&2
    exit 127
fi

# If no args, scan current dir; else scan provided paths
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
        # Scan directory recursively for *.crt (robust to spaces/newlines)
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
chmod 0755 "${WORKDIR}/yuneta/bin/check-certs-validity.sh"

# --- Profile snippet (env, limits for shells, and aliases) ---
cat > "${WORKDIR}/etc/profile.d/yuneta.sh" <<'EOF'
#!/bin/sh
# Yuneta environment
export YUNETA_DIR=/yuneta
export PATH="/yuneta/bin:/usr/sbin:/sbin:/home/yuneta/.local/bin:$PATH"

# Raise core dump, open-files and locked-memory limits for interactive shells
# (Init/service scripts also raise limits before launching daemons).
# memlock is needed by any yuno started from a shell, ycommand included: its
# yev_loop pins io_uring ring memory against RLIMIT_MEMLOCK.
ulimit -c unlimited 2>/dev/null || true
# Open files: raise the soft limit to the hard one, which pam_limits sets to
# fs.nr_open (4000000). A shell cannot raise its hard limit, and Linux refuses
# "unlimited" for open files. systemd starts a desktop terminal with a soft
# limit of 1024, whatever the hard is.
ulimit -Sn "$(ulimit -Hn)" 2>/dev/null || true
ulimit -l unlimited 2>/dev/null || true

# Handy aliases, plus the yuno binaries and agent tools on PATH.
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
chmod 0644 "${WORKDIR}/etc/profile.d/yuneta.sh"

# --- core_pattern, re-asserted after apport has had its turn ---
#
# On Ubuntu, apport.service starts AFTER systemd-sysctl.service and writes
# /proc/sys/kernel/core_pattern with its own pipe, so the value from
# /etc/sysctl.d/99-yuneta-core.conf survives the install (postinst runs
# `sysctl --system`) and is lost at the next boot. Since apport discards cores
# of binaries that did not come from a distro package, yuno cores then vanish
# with no diagnostic — the same shape as the /var/crash tug-of-war below: a
# one-shot setting losing to a later actor.
#
# Re-assert rather than fight: apport keeps reporting crashes for everything
# else, we just take core_pattern back afterwards. Ordering-only dependencies,
# so this is harmless on Debian, where apport does not exist.
# /usr/lib, not /lib: Ubuntu and Debian are merged-usr (/lib -> usr/lib), and
# this is where the unit actually lands — verified on the node, where systemd
# resolved the enable symlink to /usr/lib/systemd/system/. Shipping to /lib
# would work through the symlink but is the deprecated path.
mkdir -p "${WORKDIR}/usr/lib/systemd/system"
cat > "${WORKDIR}/usr/lib/systemd/system/yuneta-core-pattern.service" <<'EOF'
[Unit]
Description=Yuneta: re-apply kernel.core_pattern after apport
Documentation=https://doc.yuneta.io/entry-point
After=systemd-sysctl.service apport.service
ConditionPathExists=/etc/sysctl.d/99-yuneta-core.conf

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/sbin/sysctl -p /etc/sysctl.d/99-yuneta-core.conf

[Install]
WantedBy=multi-user.target
EOF
chmod 0644 "${WORKDIR}/usr/lib/systemd/system/yuneta-core-pattern.service"

# --- The node's web server, as its own unit ---
#
# It used to be started by /etc/init.d/yuneta_agent, which ran nginx and let it
# daemonize. Nothing owned it after that: systemd lost the process the moment
# it forked, so a second `start` found nothing running and tried again, and the
# new master died with "Address already in use" while the old one kept serving.
# Measured on a Rocky 9 test node, 2026-08-09.
#
# Type=exec with 'daemon off' (the wrapper adds it) makes systemd supervise the
# real master, so $MAINPID is the master and stop/reload reach it.
#
# ExecReload is a HUP of the same program (it opens the keys and tests the
# configuration first) -- reload the CONFIGURATION -- because that is what
# `systemctl reload` means everywhere else. Reopening the log files is USR1 and
# it is a different thing: logrotate does that itself, from its own postrotate,
# and must keep doing it.
mkdir -p "${WORKDIR}/usr/lib/systemd/system"
cat > "${WORKDIR}/usr/lib/systemd/system/yuneta-webserver.service" <<'EOF'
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

#   The wait before each new start grows from 2 s to 1 minute in ten starts,
#   with no limit of starts: a web server that cannot start (a library that
#   is not there, a port that another process holds) tried every 2 s for
#   ever, up to 7.44.0. systemd counts the starts since the last one that
#   somebody asked (start, restart, reset-failed): a long good run does not
#   set the count to zero, so there are ten steps, and not a few. The two
#   keys of the wait are of systemd 254; an older one (Debian 12) ignores
#   them with a warning, and waits 2 s.
Restart=on-failure
RestartSec=2
RestartSteps=10
RestartMaxDelaySec=60

#   OOMPolicy=continue: the OOM killer kills ONE process with SIGKILL. When
#   it is a worker, the master starts a new one; when it is the master,
#   Restart=on-failure starts the server again. systemd's default, stop,
#   ended the whole server when the OOM killer killed one worker, and the
#   requests in flight with it (7.34.23).
OOMPolicy=continue

[Install]
WantedBy=multi-user.target
EOF
chmod 0644 "${WORKDIR}/usr/lib/systemd/system/yuneta-webserver.service"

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
mkdir -p "${WORKDIR}/usr/lib/systemd/system"
for _unit in yuneta_agent.service yuneta_agent22.service; do
    install -m 0644 "${YUNETAS_BASE}/packages/templates/${_unit}" \
        "${WORKDIR}/usr/lib/systemd/system/${_unit}"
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
# may exec, and the second lib_t (the 203/EXEC yuneta-webserver met on Rocky).
install -d -m 0755 "${WORKDIR}/usr/libexec/yuneta"
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-node-uuid" \
    "${WORKDIR}/usr/libexec/yuneta/yuneta-node-uuid"
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-agent-cert" \
    "${WORKDIR}/usr/libexec/yuneta/yuneta-agent-cert"
# The label of the node (its uuid as a QR code), run by hand when a box is
# installed: beside yuneta-node-uuid, whose `show` it reads. Its QR needs
# qrencode (Recommends). yuneta-label-print sends it to a Brother QL label
# printer (--print), which needs rsvg-convert and python3 (Recommends).
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-node-label" \
    "${WORKDIR}/usr/libexec/yuneta/yuneta-node-label"
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-label-print" \
    "${WORKDIR}/usr/libexec/yuneta/yuneta-label-print"
# The short command of the operator: ylabel = sudo yuneta-node-label
# --title CONTROLLER --print. In /yuneta/bin (on the PATH), run as yuneta:
# it asks sudo for the root-owned tool alone.
install -m 0755 "${YUNETAS_BASE}/packages/templates/ylabel" \
    "${WORKDIR}/yuneta/bin/ylabel"
# The root half of install-package of yuneta_agent22: it downloads, checks
# and installs a yuneta-agent package in a transient unit (sudo -n). Here and
# not written by agent22 into /yuneta, where yuneta could change what root
# runs. Its header has the layout and the checks.
install -m 0755 "${YUNETAS_BASE}/packages/templates/install-package" \
    "${WORKDIR}/usr/libexec/yuneta/install-package"
# What the unit of the web server runs (7.34.48+): it starts nginx as
# yuneta-web (7.47.0+) or as yuneta when the configuration allows it, else as
# root. Root's, so root runs no file of /yuneta to start it. Its header has
# the rule.
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-webserver" \
    "${WORKDIR}/usr/libexec/yuneta/yuneta-webserver"
# The root half of the certificate commands of the agent (7.34.48+): certbot
# runs as root, the agent writes only the data of a request. Its header has
# the layout and the checks.
install -m 0755 "${YUNETAS_BASE}/packages/templates/node-certs" \
    "${WORKDIR}/usr/libexec/yuneta/node-certs"
# fail2ban of the node (7.43.0+): the jails of the web server, on, with bans
# that reach the firewall. The package runs it when its install ends (a trigger)
# and an operator runs it by hand. With it, the two scripts of tools/fail2ban
# that it calls: root runs no file of /yuneta, where tools/ is.
install -m 0755 "${YUNETAS_BASE}/packages/templates/yuneta-fail2ban" \
    "${WORKDIR}/usr/libexec/yuneta/yuneta-fail2ban"
install -m 0755 "${YUNETAS_BASE}/tools/fail2ban/install-probe-ban-escalation.sh" \
    "${WORKDIR}/usr/libexec/yuneta/install-probe-ban-escalation.sh"
install -m 0755 "${YUNETAS_BASE}/tools/fail2ban/make-fail2ban-log-readable.sh" \
    "${WORKDIR}/usr/libexec/yuneta/make-fail2ban-log-readable.sh"

# --- The wrapper the unit calls ---
#
# The single place that names the web server binary: the unit, the init
# script and the package scripts ask it to run, quit or stop the server.
# nginx is the only web server. Up to 7.34.0 a node could serve with
# openresty instead, named in /etc/yuneta/webserver, and this wrapper read
# that file.
cat > "${WORKDIR}/yuneta/bin/yuneta-webserver" <<'EOF'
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
chmod 0755 "${WORKDIR}/yuneta/bin/yuneta-webserver"

# --- Core dump directory ownership, re-asserted at every boot ---
#
# /var/crash is not necessarily ours alone (on RHEL/Rocky kdump's kexec-tools
# owns it too, as root:root 0755), and a one-shot chmod/chown in postinst holds
# only until the next package touches it — after which cores silently stop
# being written. systemd-tmpfiles re-applies this on every boot.
mkdir -p "${WORKDIR}/usr/lib/tmpfiles.d"
cat > "${WORKDIR}/usr/lib/tmpfiles.d/yuneta-crash.conf" <<'EOF'
# Yuneta: core dumps land in /var/crash (see kernel.core_pattern in
# /etc/sysctl.d/99-yuneta-core.conf). Re-assert group write for 'yuneta' here —
# applied at boot and by `systemd-tmpfiles --create`.
d /var/crash 0775 root yuneta -
EOF
chmod 0644 "${WORKDIR}/usr/lib/tmpfiles.d/yuneta-crash.conf"

# --- Kernel tuning and Core dumps to /var/crash ---
cat > "${WORKDIR}/etc/sysctl.d/99-yuneta-core.conf" <<'EOF'
# Yuneta: TCP server tuning
# yuneta: write core files to /var/crash
# Install this file in /etc/sysctl.d/ and execute `sudo sysctl --system`
#

net.core.somaxconn = 65535
# net.ipv4.tcp_max_syn_backlog = 65535
# net.ipv4.tcp_syncookies = 1
# net.ipv4.tcp_synack_retries = 2

kernel.core_uses_pid = 0
kernel.core_pattern = /var/crash/core.%e
# Uncomment to allow dumps of setuid binaries (usually not needed)
# fs.suid_dumpable = 2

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

EOF
chmod 0644 "${WORKDIR}/etc/sysctl.d/99-yuneta-core.conf"

# limits drop-in (prefer over editing /etc/security/limits.conf)
cat > "${WORKDIR}/etc/security/limits.d/99-yuneta-core.conf" <<'EOF'
# Yuneta: file limits tuning
# Install this file in /etc/security/limits.d
# and add to files /etc/pam.d/common-session and /etc/pam.d/common-session-noninteractive
# the line "session required pam_limits.so"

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
chmod 0644 "${WORKDIR}/etc/security/limits.d/99-yuneta-core.conf"

# --- logrotate drop-in for the web server of the node ---
#
# nginx has no rotation of its own: it only knows how to reopen its files when
# it gets USR1. Without this file access.log and error.log grow for the life of
# the node. Measured on the five nodes on 2026-08-05, not one log had ever been
# rotated; the busiest was writing 3.5 MB a day. Nobody noticed, because the
# failure is not an outage -- it is a file that becomes too big to read.
cat > "${WORKDIR}/etc/logrotate.d/yuneta" <<'EOF'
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
chmod 0644 "${WORKDIR}/etc/logrotate.d/yuneta"

# --- fail2ban: filter and jail for the web server of the node ---
#
# The stock nginx-botsearch filter looks for webmail, phpMyAdmin, WordPress and
# cgi-bin. Measured against 15 days of a real node's access.log it matched 1089
# lines out of 224645, while that log held 95829 refused requests. What arrives
# is .env, .git/config and a long tail of invented .php names, so the node was
# being scanned all day with nothing watching.
cat > "${WORKDIR}/etc/fail2ban/filter.d/yuneta-nginx-probe.conf" <<'EOF'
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
chmod 0644 "${WORKDIR}/etc/fail2ban/filter.d/yuneta-nginx-probe.conf"

cat > "${WORKDIR}/etc/fail2ban/jail.d/yuneta-nginx.conf" <<'EOF'
#
#   Yuneta: watch the web server of the node for probes.
#
#   logpath is written as a glob so a node without nginx is not an error: an
#   unmatched glob is skipped, while a literal path that does not exist is
#   fatal.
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
#   The nodes call each other -- the agents, the deploy tools. None of that
#   asks for a .php, so no ban has ever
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
maxretry = 3
findtime = 10m
bantime  = 1d
EOF
chmod 0644 "${WORKDIR}/etc/fail2ban/jail.d/yuneta-nginx.conf"


# --- SysV init script: the same text as the .rpm's and yuno_agent/service/ (a source node installs that copy) ---
cat > "${WORKDIR}/etc/init.d/yuneta_agent" <<'EOF'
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
chmod 0755 "${WORKDIR}/etc/init.d/yuneta_agent"

# Mirror init script into service dir with perms (handy helpers)
install -m 0755 "${WORKDIR}/etc/init.d/yuneta_agent" "${WORKDIR}/yuneta/agent/service/yuneta_agent"

# --- control file ---
#
# rpm2cpio and cpio are for a deploy center: it takes the yuneta_agent out
# of each package of a release (dpkg-deb for a .deb, rpm2cpio | cpio for a
# .rpm). Recommends, not Depends: no script of this package runs them, and
# apt-get install (install.sh, agent22 install-package) installs Recommends.
#
# nftables and iptables are for fail2ban: the ban action of Debian 13 runs
# nft, the one of Debian 12 iptables. fail2ban recommends one OR the other,
# so a node can have the one that its action does not run, or none, and then
# fail2ban counts every ban and applies none. An upgrade brings them too: apt
# installs a Recommends that is new in the package.
#
# The libraries of the web server: nginx is the one binary of the package that
# links the libraries of the system (OpenSSL, PCRE2, zlib, libcrypt). They are
# read from the binary that goes in the package, because a package made on
# another distro links other ones (libssl4 on Ubuntu 26.10). Up to 7.44.0 the
# package did not name them, and on a node without libssl.so.3 the web server
# never started.
#
# With no version: on a distro whose OpenSSL is too old for this nginx
# (Debian 12, Ubuntu 24.04) the agents still install and run, and the postinst
# says that the web server does not. A name that ends in t64 has the old name
# as its alternative: libssl3t64 of Debian 13 is libssl3 in Debian 12.
#
webserver_depends() {   # binary
    local bin="$1" needed libs lib path package depends=""
    if ! needed="$(objdump -p "$bin" | awk '$1 == "NEEDED" { print $2 }')" || [ -z "$needed" ]; then
        echo "[-] Cannot read the libraries of $bin" >&2
        return 1
    fi
    if ! libs="$(ldd "$bin")"; then
        echo "[-] ldd cannot read $bin" >&2
        return 1
    fi
    for lib in $needed; do
        # Both are of libc6. On riscv64 the binary names the loader, and ldd
        # writes it with no arrow
        case "$lib" in
            libc.so.6|ld-linux*)
                continue
                ;;
        esac
        path="$(awk -v lib="$lib" '$1 == lib && $3 ~ /^\// { print $3 }' <<< "$libs")"
        if [ -z "$path" ]; then
            echo "[-] $bin needs $lib, and this machine does not have it" >&2
            return 1
        fi
        # dpkg knows the path that the package ships: /lib or /usr/lib. For
        # a diverted one it answers only the diversion, with success, and in
        # the language of the machine
        package="$( export LC_ALL=C
            { dpkg-query -S "$path"; dpkg-query -S "/usr${path}"; dpkg-query -S "${path#/usr}"; } 2>/dev/null \
            | awk -F: '!/^diversion / { print $1; exit }')" || true
        if [ -z "$package" ]; then
            echo "[-] $bin needs $path, a file of no package of this machine: the .deb cannot say what it needs" >&2
            return 1
        fi
        case ", ${depends}, " in
            *", ${package}, "*|*", ${package} | "*)
                continue
                ;;
        esac
        if [ "$package" != "${package%t64}" ]; then
            package="${package} | ${package%t64}"
        fi
        depends="${depends}, ${package}"
    done
    printf '%s' "$depends"
}

WEBSERVER_DEPENDS=""
if [ -x "${WORKDIR}/yuneta/bin/nginx/sbin/nginx" ]; then
    if ! WEBSERVER_DEPENDS="$(webserver_depends "${WORKDIR}/yuneta/bin/nginx/sbin/nginx")"; then
        exit 2
    fi
    echo "[i] Dependencies of the web server: ${WEBSERVER_DEPENDS#, }"
fi

cat > "${WORKDIR}/DEBIAN/control" <<EOF
Package: ${PROJECT}
Version: ${VERSION}-${RELEASE}
Section: utils
Priority: optional
Architecture: ${ARCHITECTURE}
Homepage: https://yuneta.io
Maintainer: ArtGins S.L. <support@artgins.com>
Depends: adduser, lsb-base, rsync, locales, rsyslog, init-system-helpers, gdb, logrotate${WEBSERVER_DEPENDS}
Recommends: curl, vim, sudo, tree, pipx, fail2ban, nftables, iptables, net-tools, locate, qrencode, librsvg2-bin, python3, rpm2cpio, cpio
Suggests: git, mercurial, make, cmake, ninja-build, gcc, clang, g++, python3-dev, python3-pip, python3-setuptools, python3-tk, python3-wheel, python3-venv, python3-websockets, libjansson-dev, libpcre2-dev, liburing-dev, libcurl4-openssl-dev, zlib1g-dev, libssl-dev, perl, dos2unix, postgresql-server-dev-all, libpq-dev, kconfig-frontends, telnet, patch, gettext, snapd, gh
Description: Yuneta's Agent
 Yuneta Agent binaries, runtime directories, systemd units (and a SysV script
 for other inits), certbot hooks and helpers.
EOF

# --- conffiles (mark config files; dpkg removes these only on purge) ---
#
# EVERY file the package ships under /etc is listed here, as the .rpm marks
# each one %config(noreplace). A file left out is overwritten by every
# upgrade without a word: sysctl.d and limits.d were, up to 7.31.28, so a
# node's own tuning of them was lost at each upgrade. The list of what the
# package puts outside /yuneta is docs/doc.yuneta.io/files-outside-yuneta.md.
cat > "${WORKDIR}/DEBIAN/conffiles" <<'EOF'
/etc/profile.d/yuneta.sh
/etc/sysctl.d/99-yuneta-core.conf
/etc/security/limits.d/99-yuneta-core.conf
/etc/sudoers.d/90-yuneta
/etc/init.d/yuneta_agent
/etc/letsencrypt/renewal-hooks/deploy/reload-certs
/etc/logrotate.d/yuneta
/etc/fail2ban/filter.d/yuneta-nginx-probe.conf
/etc/fail2ban/jail.d/yuneta-nginx.conf
EOF

if [ -f "${WORKDIR}/etc/yuneta/authorized_keys" ]; then
    echo "/etc/yuneta/authorized_keys" >> "${WORKDIR}/DEBIAN/conffiles"
fi

# --- triggers: fail2ban is set up when every package is configured ---
#
# In an install that brings fail2ban too, dpkg can configure this package
# first, and the configuration of fail2ban is not in its place yet
# (*.dpkg-new). So the postinst does not set it up: it activates a trigger of
# its own, and dpkg runs `postinst triggered` at the end. The two files are
# the ones of fail2ban and nftables: installed after this package, they
# activate it too.
cat > "${WORKDIR}/DEBIAN/triggers" <<'EOF'
interest-noawait yuneta-fail2ban
interest-noawait /usr/bin/fail2ban-client
interest-noawait /usr/sbin/nft
EOF

# --- service helpers: the same text as the .rpm's and yuno_agent/service/ (update-rc.d or chkconfig) ---
cat > "${WORKDIR}/yuneta/agent/service/install-yuneta-service.sh" <<'EOF'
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
chmod 0755 "${WORKDIR}/yuneta/agent/service/install-yuneta-service.sh"

cat > "${WORKDIR}/yuneta/agent/service/remove-yuneta-service.sh" <<'EOF'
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
chmod 0755 "${WORKDIR}/yuneta/agent/service/remove-yuneta-service.sh"

# --- Certbot installer (ops helper) ---
# Same path on both families (`install-certbot.sh`), so operators and install.sh
# have one name to know; only the mechanism differs (snap here, EPEL dnf on
# RHEL). `install-certbot-snap.sh` stays as a symlink — it is the name shipped
# up to 7.8.5 and it appears in operators' notes.
cat > "${WORKDIR}/yuneta/bin/install-certbot.sh" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# Install certbot from Snap and make it visible at /usr/bin/certbot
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

export DEBIAN_FRONTEND=noninteractive

# Ensure snapd is present (Debian/Ubuntu)
if ! command -v snap >/dev/null 2>&1; then
    if command -v apt-get >/dev/null 2>&1; then
        apt-get update -y || true
        apt-get install -y --no-install-recommends snapd
        # Ensure snapd services are up before using snap
        systemctl enable --now snapd snapd.apparmor 2>/dev/null || true
    else
        echo "apt-get not found; cannot install snapd automatically." >&2
        exit 1
    fi
fi

# Wait for snapd to finish seeding before asking it for anything.
#
# This used to be `sleep 3` plus `snap wait ... 2>/dev/null || true`: the one
# safeguard against the race, silenced. When snapd cannot seed, every later
# command fails with something that looks unrelated -- "context canceled" from
# a store POST -- and the real cause never reaches the operator. Bounded,
# because `snap wait` has no timeout of its own and a broken snapd would
# otherwise hang the whole installer.
echo "[i] Waiting for snapd to finish seeding…"
if ! timeout 180 snap wait system seed.loaded; then
    echo "[!] snapd did not finish seeding within 180s; continuing anyway." >&2
fi

# Install core + certbot, retrying. snapd restarts itself right after being
# installed, and a store request in flight when that happens dies with
# "context canceled". These operations are idempotent, so retrying is safe.
snap_try() {
    _n=0
    while :; do
        if snap "$@"; then
            return 0
        fi
        _n=$((_n + 1))
        if [ "$_n" -ge 3 ]; then
            return 1
        fi
        echo "[i] 'snap $1' failed (attempt ${_n}/3); retrying in 5s…" >&2
        sleep 5
    done
}

# core is not fatal on its own: certbot pulls what it needs. It is still
# reported, because it failing is the first sign that snapd is unusable.
snap_try install core || echo "[!] 'snap install core' failed; see the error above." >&2
snap_try refresh core || true

if ! snap_try install --classic certbot; then
    cat >&2 <<'CERTBOT_FAIL'

[!] certbot could NOT be installed from snap. The error above is the real one:
      "context canceled"        -> snapd aborted the request: it restarts just
                                   after being installed, or it never seeded.
      dial tcp / no such host   -> this machine cannot reach api.snapcraft.io.
      deadline exceeded         -> it can reach it, but something drops it.

    Diagnose before retrying:
      uname -r                     # an OVH kernel may lack what snapd needs
      snap debug sandbox-features  # snapd says what the kernel denies it
      snap changes
      journalctl -u snapd -n 80

    Debian also packages certbot (`apt install certbot`), but READ THIS FIRST:
    the distro package has NO dns-ovh plugin. Debian ships cloudflare, desec,
    google, infomaniak, rfc2136, route53 and standalone only, so a node whose
    certificates use `authenticator = dns-ovh` CANNOT renew them with it. It
    also takes over /usr/bin/certbot and adds a second renewal timer next to
    snap's, both pointed at the same /etc/letsencrypt.
CERTBOT_FAIL
    exit 1
fi

# Make certbot visible even if /snap/bin isn't in PATH
if [ -x /snap/bin/certbot ]; then
    if [ ! -e /usr/bin/certbot ]; then
        ln -s /snap/bin/certbot /usr/bin/certbot
    elif [ ! -L /usr/bin/certbot ]; then
        echo "[!] /usr/bin/certbot is a real file, not a symlink to the snap:" >&2
        echo "    another certbot (most likely the apt package) owns it. Two" >&2
        echo "    certbots renewing the same /etc/letsencrypt is a hazard, and" >&2
        echo "    the apt one cannot use dns-ovh. Keep one of them." >&2
    fi
fi

# Ensure deploy-hook directory exists (also created by the .deb)
install -d -m 0755 /etc/letsencrypt/renewal-hooks/deploy

echo
echo "[i] Certbot version:"
/usr/bin/certbot --version || true

echo
echo "[i] Certbot renewal timers (snap-managed):"
systemctl list-timers | grep -E 'certbot|snap' || true

cat <<'HINT'

Next steps (examples):

  # Standalone (temporarily free port 80)
  # service yuneta_agent stop && /usr/bin/certbot certonly --standalone -d example.com && service yuneta_agent start

  # Webroot (recommended if your Yuneta nginx serves HTTP):
  # 1) In your web server block, add:
  #    location /.well-known/acme-challenge/ {
  #        root /yuneta/share/certbot-webroot;
  #        default_type text/plain;
  #    }
  #    (reload web server)
  # 2) Create the webroot dir:
  #    mkdir -p /yuneta/share/certbot-webroot
  # 3) Issue:
  #    /usr/bin/certbot certonly --webroot -w /yuneta/share/certbot-webroot -d example.com

Your .deb already installs a deploy hook at:
/etc/letsencrypt/renewal-hooks/deploy/reload-certs
It copies renewed certs to /yuneta/store/certs/, reloads the selected web server, and restarts Yuneta.

DNS-01 with a provider plugin (dns-ovh, dns-cloudflare, dns-route53, ...):
only plain certbot is installed above, the plugins are separate snaps, and
the FIRST of these two commands is the one nobody guesses -- without it the
install fails with a message about trusting the plugin author, which snap
prints inside a box that is easy to miss:

  snap set certbot trust-plugin-with-root=ok
  snap install certbot-dns-<provider>

That acknowledges the plugin runs as root. Verify with `certbot plugins`;
the plugin must appear there, and `snap connections certbot` must show
certbot:plugin joined to the plugin snap.

Note this is where Debian and RHEL genuinely differ: the RHEL side gets its
plugins as ordinary rpms (`dnf install python3-certbot-dns-<provider>`),
because EPEL packages them. The Debian archive does not package all of them
-- dns-ovh, for one, exists nowhere but the snap.
HINT
EOF
chmod 0755 "${WORKDIR}/yuneta/bin/install-certbot.sh"
ln -sf install-certbot.sh "${WORKDIR}/yuneta/bin/install-certbot-snap.sh"

# --- Let's Encrypt: deploy hook to copy + reload (packages/templates) ---
# Each step runs independently: individual failures are logged but do NOT
# abort the hook (set +e) so that one broken yuno does not block the rest.
# The hook touches /var/lib/yuneta/last-deploy-hook-run on success so an
# internal auto-sync monitor can detect hooks that never fired.
install -m 0755 "${YUNETAS_BASE}/packages/templates/reload-certs" "${WORKDIR}/etc/letsencrypt/renewal-hooks/deploy/reload-certs"

# --- Restart helper: prefer SysV restart when root; fallback otherwise ---
cat > "${WORKDIR}/yuneta/bin/restart-yuneta" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# Restart Yuneta stack. If root, prefer service restart; otherwise
# yshutdown of the yunos + a restart of the agent's unit (sudo -n
# systemctl), or yshutdown + agent start on a node without the units.
# The arguments go to yshutdown (-s: logcenter is not stopped).
#######################################################################
set -euo pipefail

# If root, prefer SysV service restart; else fallback to yshutdown + start
if [ "${EUID:-$(id -u)}" -eq 0 ]; then
    if command -v invoke-rc.d >/dev/null 2>&1; then
        invoke-rc.d yuneta_agent restart || true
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

# Optional web reloads (usually handled by the certbot hook already)
# sudo -n /usr/libexec/yuneta/yuneta-webserver reload || true
EOF
chmod 0755 "${WORKDIR}/yuneta/bin/restart-yuneta"

# --- Helper: check queues of messages ---
cat > "${WORKDIR}/yuneta/bin/colas2.sh" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# colas2.sh
# Scan two-level queue dirs and call list_queue_msgs2 on each.
#
# Usage:
#   colas2.sh                       # scan default base
#   colas2.sh <base_dir> [args...]  # scan <base_dir> and pass [args...] to list_queue_msgs2
#######################################################################
set -euo pipefail

LIST_BIN="/yuneta/bin/list_queue_msgs2"

# Determine base dir and the rest of args to forward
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

# Ensure we don't iterate literal patterns when no matches
shopt -s nullglob

# Iterate two levels: <BASE>/<QUEUE>/<QUEUE2>/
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
chmod 0755 "${WORKDIR}/yuneta/bin/colas2.sh"

# --- Dev stack installer (optional helper) ---
cat > "${WORKDIR}/yuneta/bin/install-yuneta-dev-deps.sh" <<'EOF'
#!/usr/bin/env bash
#######################################################################
# Install recommended developer dependencies for building new Yunos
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

export DEBIAN_FRONTEND=noninteractive

# One apt update up-front
if command -v apt-get >/dev/null 2>&1; then
    apt-get update -y || true
else
    echo "apt-get not found; this helper supports Debian/Ubuntu systems only." >&2
    exit 1
fi

# Packages requested (installed individually to tolerate missing ones)
PKGS=(
    git mercurial make cmake ninja-build
    gcc clang g++
    python3-dev python3-pip python3-setuptools
    python3-tk python3-wheel python3-venv python3-websockets
    libjansson-dev libpcre2-dev liburing-dev libcurl4-openssl-dev
    zlib1g-dev libssl-dev
    perl dos2unix tree curl wget
    postgresql-server-dev-all libpq-dev
    kconfig-frontends telnet pipx
    patch gettext fail2ban nftables iptables rsync gh
)

# Extra commonly-needed build meta packages
PKGS+=(build-essential pkg-config ca-certificates linux-libc-dev)

echo "[i] Installing dev packages (no recommends)…"
FAILED=()
for p in "${PKGS[@]}"; do
    echo " -> $p"
    if ! apt-get install -y --no-install-recommends "$p"; then
        echo "[!] failed: $p (continuing)"
        FAILED+=("$p")
    fi
done

# Refresh CA bundle if available (helps TLS in builds/fetches)
if command -v update-ca-certificates >/dev/null 2>&1; then
    update-ca-certificates || true
fi

# The yunetas CLI, with pipx. kconfiglib is a dependency of the CLI since 1.3.0
# (yunetas menuconfig, yunetas config); --include-deps also puts its scripts
# (menuconfig, alldefconfig) in the PATH. This script runs as root, but the
# CLI must land in the OPERATOR's ~/.local/bin — the staged
# profile.d/yuneta.sh already puts /home/yuneta/.local/bin on PATH. Install
# for 'yuneta' when it exists, else for the sudo caller, else for root.
if command -v pipx >/dev/null 2>&1; then
    pipx_user="root"
    if id yuneta >/dev/null 2>&1; then
        pipx_user="yuneta"
    elif [ -n "${SUDO_USER:-}" ] && [ "${SUDO_USER}" != "root" ]; then
        pipx_user="${SUDO_USER}"
    fi
    run_pipx() {
        if [ "${pipx_user}" = "root" ]; then
            pipx "$@"
        else
            runuser -l "${pipx_user}" -c "pipx $*"
        fi
    }
    # A kconfiglib of its own (the installation guide asked for one before the
    # CLI carried it, CLI 1.3.0) holds the names of its scripts in
    # ~/.local/bin, and every 'pipx upgrade yunetas' then warns that it does
    # not modify them: removed.
    if run_pipx list --short 2>/dev/null | grep -q '^kconfiglib '; then
        echo "[i] Removing the kconfiglib of its own (the yunetas CLI carries it since 1.3.0)…"
        run_pipx uninstall kconfiglib || echo "[!] pipx uninstall kconfiglib failed (continuing)"
    fi
    # An installed CLI is reinstalled at the last version: 'pipx install' of an
    # installed package does nothing, and the CLI of a node stayed at the
    # version of its first install (1.0.7 on a board in 2026-12).
    if run_pipx list --short 2>/dev/null | grep -q '^yunetas '; then
        echo "[i] Reinstalling yunetas via pipx, last version (user: ${pipx_user})…"
        run_pipx reinstall yunetas || echo "[!] pipx reinstall yunetas failed (continuing)"
    else
        echo "[i] Installing yunetas via pipx (user: ${pipx_user})…"
        run_pipx install --include-deps yunetas || echo "[!] pipx install yunetas failed (continuing)"
    fi
else
    echo "[!] pipx not installed; the yunetas CLI is not installed." >&2
fi

if [ "${#FAILED[@]}" -eq 0 ]; then
    echo "[✓] Dev environment ready — all ${#PKGS[@]} packages installed."
else
    echo "[!] ${#FAILED[@]} package(s) NOT installed: ${FAILED[*]}" >&2
fi
EOF
chmod 0755 "${WORKDIR}/yuneta/bin/install-yuneta-dev-deps.sh"

# --- Copy-certs helper (packages/templates): run as root, it reads the keys of
# /etc/letsencrypt and yuneta writes /yuneta/store/certs; certs.list or
# auto-discovery ---
install -m 0755 "${YUNETAS_BASE}/packages/templates/copy-certs.sh" "${WORKDIR}/yuneta/store/certs/copy-certs.sh"

# --- Provide a commented template certs.list (admin can edit later) ---
# By default use auto-discover
#cat > "${WORKDIR}/yuneta/store/certs/certs.list" <<'EOF'
## One certificate name per line (matching directory name under /etc/letsencrypt/live)
## Example:
## example.com
## api.example.com
#EOF
#chmod 0644 "${WORKDIR}/yuneta/store/certs/certs.list"

# --- Make yuneta sudo (NOPASSWD) ---
cat > "${WORKDIR}/etc/sudoers.d/90-yuneta" <<'EOF'
# User rules for yuneta
yuneta ALL=(ALL) NOPASSWD:ALL
EOF
chmod 0440 "${WORKDIR}/etc/sudoers.d/90-yuneta"

# --- preinst (save the node's web config before dpkg can drop it) ---
cat > "${WORKDIR}/DEBIAN/preinst" <<'EOF'
#!/bin/sh
#######################################################################
# preinst
# - Save the node's web server configuration before dpkg touches it.
#
# Until 7.9.0 the package OWNED /yuneta/bin/nginx/conf/nginx.conf and
# overwrote it on every upgrade. 7.9.1 stopped shipping it — a file the
# package does not contain cannot be overwritten — but dpkg DELETES files
# an upgrade no longer provides, so the very transition that fixes the
# overwrite would delete the operator's config instead. It did, on two
# nodes, and the GUIs went down with it.
#
# Copy it aside here, before the unpack; postinst puts it back.
#######################################################################
set -e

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
# So this is a refusal by default, not a warning: it has to be a decision
# somebody took, not something an `apt install` did to a build node on its
# way past. This check runs FIRST, before anything is saved or unpacked.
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

       sudo YUNETAS_FORCE_OVER_SOURCE=1 apt install ./<package>.deb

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

# --- Adopt a conffile the node has but dpkg does not own ---
#
# /etc/logrotate.d/yuneta reached some nodes by hand before it shipped in the
# package. dpkg does not own it there, so on upgrade it reports the file as
# "created by you or by some script" and ASKS what to do. That question is
# fatal for the supported install path, `curl ... | sudo sh`, which gives dpkg
# no stdin: it reads EOF and leaves the package half configured. Three nodes
# at once on 7.11.0.
#
# Move the unowned copy aside so dpkg can lay down its own without asking.
# The old one stays next to it, named the way dpkg names these, so nothing is
# lost and the operator can compare.
for _cf in /etc/logrotate.d/yuneta; do
    if [ -e "$_cf" ] && ! dpkg-query -S "$_cf" >/dev/null 2>&1; then
        mv -f "$_cf" "${_cf}.dpkg-bak" || true
    fi
done

_conf="/yuneta/bin/nginx/conf"
if [ -f "${_conf}/nginx.conf" ]; then
    cp -a "${_conf}/nginx.conf" "${_conf}/nginx.conf.pkgsave"
    echo "[preinst] saved ${_conf}/nginx.conf"
fi

exit 0
EOF
chmod 0755 "${WORKDIR}/DEBIAN/preinst"

# --- postinst (create login user, add to wide groups, locales, syslog, SysV enable) ---
cat > "${WORKDIR}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
#######################################################################
# postinst
# - Ensure 'yuneta' login user with home /home/yuneta (bash shell)
# - Add 'yuneta' to a wide set of system-access groups (dialout, tty, netdev,
#   etc.) when this script creates the user, or to the ones of YUNETA_GROUPS
# - Create agent configs if missing (do not overwrite)
# - Install authorized_keys
# - Ensure locales (en_US.UTF-8, es_ES.UTF-8)
# - Ensure rsyslog (/var/log/syslog)
# - Enable/start SysV service (idempotent)
#######################################################################
set -eu

ACTION="${1:-}"  # <-- capture dpkg action BEFORE any manipulation

info() { echo "[postinst] $*"; }
warn() { echo "[postinst] WARNING: $*" >&2; }

# A trigger (DEBIAN/triggers): fail2ban, and nothing of what follows. A
# failure of it never fails the install.
if [ "$ACTION" = "triggered" ]; then
    _f2b_rc=0
    timeout 300 /usr/libexec/yuneta/yuneta-fail2ban setup --installing || _f2b_rc=$?
    if [ "$_f2b_rc" -ne 0 ]; then
        warn "fail2ban of this node is not right (see above). To see it: sudo /usr/libexec/yuneta/yuneta-fail2ban check"
        logger -t yuneta_agent_deb "WARNING: yuneta-fail2ban setup --installing exited with ${_f2b_rc}" || true
    fi
    exit 0
fi

# Create 'yuneta' login user if missing
YUNETA_CREATED=0
if ! id -u yuneta >/dev/null 2>&1; then
    YUNETA_CREATED=1
    info "Creating login user 'yuneta' (non-system)…"
    adduser --home /home/yuneta --shell /bin/bash --gecos "Yuneta User" --disabled-password yuneta || true
else
    UID_NOW="$(id -u yuneta || echo 0)"
    if [ "$UID_NOW" -lt 1000 ]; then
        warn "'yuneta' exists with system UID ($UID_NOW < 1000). Keeping UID."
    fi
fi

# Ensure home exists and owned by user
install -d -o yuneta -g yuneta -m 0755 /home/yuneta || true

# The user of the web server (7.47.0+), before the web server starts below:
# no password, no shell, no sudo, no group but its own
/usr/libexec/yuneta/yuneta-webserver add-user \
    || warn "no user yuneta-web: the web server runs as yuneta"

# Add 'yuneta' to a broad, practical set of system-access groups, when this
# script created the user, or when YUNETA_GROUPS gives a list. The groups of a
# user that was here before are the site's: up to 7.34.57 every upgrade put
# yuneta again in the groups that an administrator had taken it out of, and
# in docker or lxd (root by another name) when they came after the package.
DEFAULT_GROUPS="adm,sudo,tty,dialout,cdrom,audio,video,plugdev,netdev,render,input,gpio,i2c,spi,uucp,wireshark,bluetooth,scanner,lp,lpadmin,sambashare,docker,libvirt,kvm,lxd"
# Never name the list GROUPS: in bash that variable cannot be assigned and
# expands to the gid of the caller (the .rpm, whose /bin/sh is bash, put
# yuneta in the group root that way up to 7.34.20). Debian's /bin/sh is dash,
# but a postinst must not depend on which shell /bin/sh is.
GROUP_LIST="${YUNETA_GROUPS:-}"
if [ -z "$GROUP_LIST" ] && [ "$YUNETA_CREATED" = "1" ]; then
    GROUP_LIST="$DEFAULT_GROUPS"
fi
if [ -z "$GROUP_LIST" ]; then
    info "The groups of 'yuneta' stay as they are (to add groups: YUNETA_GROUPS=<g1>,<g2>)."
fi
CREATE_MISSING="${YUNETA_CREATE_MISSING_GROUPS:-0}"

# SAFE iteration: do NOT use `set --` (it would clobber $1)
OLDIFS="$IFS"
IFS=','; set -f
for grp in $GROUP_LIST; do
    [ -z "$grp" ] && continue
    if getent group "$grp" >/dev/null 2>&1; then
        usermod -aG "$grp" yuneta || true
        # info "Added 'yuneta' to group: $grp"
    else
        if [ "$CREATE_MISSING" = "1" ]; then
            info "Creating missing group: $grp"
            groupadd "$grp" || true
            usermod -aG "$grp" yuneta || true
            info "Added 'yuneta' to newly created group: $grp"
        fi
    fi
done
set +f; IFS="$OLDIFS"

# Ensure agent configs exist without overwriting existing ones.
# The default node_owner is "none": a standalone node with no
# controlcenter. The agent only dials the controlcenter when
# node_owner != "none" (see c_agent.c mt_start), so "none" keeps a
# fresh box quiet instead of looping on getaddrinfo() for a URL that
# does not resolve. Operators WITH a controlcenter set it as:
#   YUNETA_OWNER=mycompany sudo apt install ./yuneta-agent.deb
# which substitutes "none" with their owner. The .json files are
# conffiles and are never overwritten on upgrade.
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

# Web server configuration is owned by the NODE: the package no longer
# carries nginx.conf or conf.d/ (see the payload strip in the builder), so
# an upgrade cannot touch what the operator wrote. Seed a first install
# from the pristine nginx.conf.default that the nginx build ships.
_conf="/yuneta/bin/nginx/conf"
if [ -d "${_conf}" ]; then
    if [ ! -d "${_conf}/conf.d" ]; then
        mkdir -p "${_conf}/conf.d"
        chown yuneta:yuneta "${_conf}/conf.d" 2>/dev/null || true
    fi
    if [ ! -e "${_conf}/nginx.conf" ]; then
        if [ -e "${_conf}/nginx.conf.pkgsave" ]; then
            # dpkg dropped it as an obsolete package file (it was
            # package-owned until 7.9.0). Put the NODE's own config back —
            # seeding the stock default here would be the very overwrite
            # this release exists to stop.
            install -o yuneta -g yuneta -m 0644 -T \
                "${_conf}/nginx.conf.pkgsave" "${_conf}/nginx.conf"
            info "restored ${_conf}/nginx.conf from the pre-upgrade copy"
        elif [ -e "${_conf}/nginx.conf.default" ]; then
            install -o yuneta -g yuneta -m 0644 -T \
                "${_conf}/nginx.conf.default" "${_conf}/nginx.conf"
            # A robot that asks for a file that is not there is a 404 of the
            # access log, not an error of the server: without this line each
            # one is an [error] too, and the daily report shows it as new.
            sed -i 's/^http {$/&\n    log_not_found  off;/' "${_conf}/nginx.conf"
            info "seeded ${_conf}/nginx.conf from nginx.conf.default"
        else
            warn "no ${_conf}/nginx.conf and no default to seed it from"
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

# Locales: ensure en_US.UTF-8 and es_ES.UTF-8
if command -v locale-gen >/dev/null 2>&1; then
    sed -i 's/^[# ]*en_US.UTF-8 UTF-8/en_US.UTF-8 UTF-8/' /etc/locale.gen || true
    sed -i 's/^[# ]*es_ES.UTF-8 UTF-8/es_ES.UTF-8 UTF-8/' /etc/locale.gen || true
    grep -q '^en_US.UTF-8 UTF-8' /etc/locale.gen || echo 'en_US.UTF-8 UTF-8' >> /etc/locale.gen
    grep -q '^es_ES.UTF-8 UTF-8' /etc/locale.gen || echo 'es_ES.UTF-8 UTF-8' >> /etc/locale.gen
    locale-gen || true
    update-locale LANG=en_US.UTF-8 LANGUAGE="en_US:es_ES" || true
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
# Re-assert it now, and let systemd-tmpfiles do it again on every boot.
if command -v systemd-tmpfiles >/dev/null 2>&1; then
    systemd-tmpfiles --create /usr/lib/tmpfiles.d/yuneta-crash.conf >/dev/null 2>&1 || true
fi

# --- apport: turn it off, it has no mission on a Yuneta node ---
#
# apport is Ubuntu's crash TELEMETRY client: it captures crashes, turns them
# into deduplicated reports and ships them to errors.ubuntu.com so Canonical
# can find bugs in the packages Ubuntu ships. Its beneficiary is the
# distribution, not this machine. It grabs kernel.core_pattern to do that, and
# it deliberately DISCARDS crashes of binaries outside its packaging allowlist
# (/bin /boot /etc /initrd /lib /sbin /opt /usr /var) — /yuneta is not on it,
# so every yuno core is dropped, silently, with no report and no file.
#
# On a dedicated Yuneta node that trade is all cost: there is no desktop, no
# one to approve an upload, and its telemetry helps nobody here. Ubuntu Server
# images usually ship it disabled for the same reason.
if [ -f /etc/default/apport ]; then
    sed -i 's/^enabled=1/enabled=0/' /etc/default/apport || true
fi
if command -v systemctl >/dev/null 2>&1; then
    systemctl disable --now apport.service >/dev/null 2>&1 || true
fi

# WARNING: order matters. `apport --stop` does NOT restore our value — it writes
# the bare word "core", which makes the kernel drop cores into the crashing
# process's CWD. So our sysctl has to be re-applied AFTER apport is stopped,
# never before.
if command -v systemctl >/dev/null 2>&1; then
    systemctl daemon-reload >/dev/null 2>&1 || true
    # Kept as a backstop: an apport upgrade can re-enable itself, and this is
    # the third setting today that a later actor silently took over.
    systemctl enable yuneta-core-pattern.service >/dev/null 2>&1 || true
    systemctl start yuneta-core-pattern.service >/dev/null 2>&1 || true

    # --- hand the web server over to its own unit ---
    #
    # TRANSITION, and it is the part that has to be right: before this
    # version /etc/init.d/yuneta_agent started the web server itself and let
    # it daemonize, so on upgrade there is a master holding :80 and :443 that
    # the unit knows nothing about. Ask it to finish first, then start the
    # unit -- otherwise ExecStart dies with "Address already in use" and the
    # node is left serving from a process nobody owns, which is the bug this
    # unit exists to end.
    #
    # It is a short interruption of the node's web server, at upgrade only.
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
        logger -t yuneta_agent_deb \
            "WARNING: yuneta-webserver.service did not start — the node is NOT serving web"
    fi
else
    sysctl -p /etc/sysctl.d/99-yuneta-core.conf >/dev/null 2>&1 || true
fi

# --- can the web server run on this node? ---
#
# Its unit does not say it here: Type=exec is "active" as soon as its script
# runs, so a nginx that cannot load its libraries passed the question above,
# and the install ended without a word (Ubuntu 26.10, up to 7.44.0).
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
        logger -t yuneta_agent_deb "WARNING: the web server cannot run on this node: ${_web_out}" || true
    fi
    if [ "$_web_file" != "/dev/null" ]; then
        rm -f "$_web_file"
    fi
fi

if [ "$(cat /proc/sys/kernel/core_pattern 2>/dev/null)" != "/var/crash/core.%e" ]; then
    logger -t yuneta_agent_deb \
        "WARNING: kernel.core_pattern is not /var/crash/core.%e — yuno core dumps will not land there"
fi

# Apply kernel settings and reload systemd units
if command -v sysctl >/dev/null 2>&1; then
    sysctl --system >/dev/null 2>&1 || true
fi

# SSH authorized_keys for 'yuneta' (merge, idempotent)
if [ -s /etc/yuneta/authorized_keys ]; then
    umask 077
    install -d -o yuneta -g yuneta -m 0700 /home/yuneta/.ssh || true
    install -m 0600 "/etc/yuneta/authorized_keys" "/home/yuneta/.ssh/authorized_keys"
    chown yuneta:yuneta "/home/yuneta/.ssh/authorized_keys"
fi

# Ensure classic /var/log/syslog via rsyslog
if command -v systemctl >/dev/null 2>&1; then
    systemctl enable --now rsyslog || true
else
    if [ -x /etc/init.d/rsyslog ]; then
        if command -v update-rc.d >/dev/null 2>&1; then
            update-rc.d rsyslog defaults >/dev/null 2>&1 || true
        fi
        /etc/init.d/rsyslog start || true
    fi
fi

# --- Enable rc symlinks always; start only on configure/reconfigure ---

# Ensure the init script is present (idempotent)
if [ ! -x /etc/init.d/yuneta_agent ] && [ -x /yuneta/agent/service/yuneta_agent ]; then
    install -m 0755 /yuneta/agent/service/yuneta_agent /etc/init.d/yuneta_agent
    info "Installed /etc/init.d/yuneta_agent"
fi

# Create /etc/rc*.d/ symlinks (idempotent; harmless if they already exist)
if [ -x /usr/sbin/update-rc.d ] && [ -e /etc/init.d/yuneta_agent ]; then
    /usr/sbin/update-rc.d yuneta_agent defaults || info "update-rc.d returned $?"
fi

# Start only on configure / reconfigure
#
#   Under systemd, the agents run in their units, and they are RESTARTED,
#   not started: an agent the SysV script started left its generated unit
#   "active (exited)", and a start of an active unit does nothing -- the
#   agent the prerm stopped would stay stopped. The main agent first, and
#   agent22 only once it runs: at no moment are both down. Verified on
#   a Debian 13 staging node, 2026-10-02.
#   An agent running OUTSIDE its unit (the SysV script started it, or a
#   hand-run --start; the unit has no main pid, though it may say "active
#   (exited)") is stopped first with its own --stop: a unit started
#   beside it would find it running and leave, and systemd would then run
#   the unit's ExecStop. Then the unit is (re)started.
#   "Once it runs" means once the main agent ANSWERS a command: the units
#   are Type=forking, so `systemctl restart` succeeds when the process has
#   forked, not when the agent works. A main agent that starts and then
#   dies, or never answers, leaves agent22 running its old binary: the way
#   into the node, to install a package that fixes it. An agent22 that does
#   not run has nothing to keep, and is started even then.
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
#   The check of `yunetas restart-agents`: '*list-realms' on the local url
#   of the main agent, for up to 60 s. A ycommand with no agent to talk to
#   retries for ever, so each try has its own timeout. The clock is
#   /proc/uptime, which no change of the date moves.
_main_agent_answers() {
    if [ ! -x /yuneta/bin/ycommand ]; then
        echo "[postinst] /yuneta/bin/ycommand is not there: cannot tell whether yuneta_agent answers" >&2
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
case "$ACTION" in
    configure|reconfigure)
        info "Starting service…"
        if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
            systemctl daemon-reload || true
            systemctl enable yuneta_agent.service yuneta_agent22.service >/dev/null 2>&1 || true
            _main_failed=""
            if ! _agent_into_its_unit yuneta_agent; then
                _main_failed="did not start: systemctl status yuneta_agent"
            elif ! _main_agent_answers; then
                _main_failed="started but does not answer '*list-realms' on its local url in 60 s: journalctl -u yuneta_agent"
            fi
            if [ -z "$_main_failed" ]; then
                _agent_into_its_unit yuneta_agent22 \
                    || logger -t yuneta_agent_deb "WARNING: yuneta_agent22.service did not start"
            elif _agent_runs yuneta_agent22; then
                logger -t yuneta_agent_deb \
                    "WARNING: yuneta_agent.service ${_main_failed}; yuneta_agent22 left as it was, the way into the node"
                echo "[postinst] WARNING: yuneta_agent.service ${_main_failed}. yuneta_agent22 left as it was: it is the way into the node" >&2
            else
                logger -t yuneta_agent_deb \
                    "WARNING: yuneta_agent.service ${_main_failed}; yuneta_agent22 did not run, started"
                echo "[postinst] WARNING: yuneta_agent.service ${_main_failed}. yuneta_agent22 did not run: it is started, as a way into the node" >&2
                _agent_into_its_unit yuneta_agent22 \
                    || logger -t yuneta_agent_deb "WARNING: yuneta_agent22.service did not start"
            fi
        elif [ "$UUID_DEFERRED" = "1" ]; then
            #   A container or chroot without systemd and no node uuid: this may be the
            #   build of an image, and the agents' start (the SysV script runs
            #   yuneta-node-uuid ensure, and node_uuid() writes one of its own)
            #   would store a uuid that every container of it claims.
            info "A container or chroot without systemd and no node uuid yet: the agents are NOT started by the install (this may be the build of an image). Start them there: /etc/init.d/yuneta_agent start"
            logger -t yuneta_agent_deb "agents not started: a container or chroot without systemd and no node uuid (an image may be in the making)" || true
        elif command -v invoke-rc.d >/dev/null 2>&1; then
            invoke-rc.d yuneta_agent start || true
        else
            /etc/init.d/yuneta_agent start || true
        fi
        ;;
    *)
        : # not starting on other actions (e.g. triggered/abort*)
        ;;
esac

# Ensure pam_limits.so is enabled in PAM session files
for pam_file in /etc/pam.d/common-session /etc/pam.d/common-session-noninteractive; do
    if [ -f "$pam_file" ]; then
        if ! grep -q '^session[[:space:]]\+required[[:space:]]\+pam_limits\.so' "$pam_file"; then
            echo "Adding 'session required pam_limits.so' to $pam_file"
            echo 'session required pam_limits.so' >> "$pam_file"
        fi
    fi
done

# fail2ban, at the end of this run of dpkg (`postinst triggered`, above)
case "$ACTION" in
    configure|reconfigure)
        dpkg-trigger --no-await yuneta-fail2ban \
            || warn "fail2ban is not set up. As root: /usr/libexec/yuneta/yuneta-fail2ban setup"
        ;;
esac

# --- friendly reminder for developers ---
printf "\n[Yuneta] To install developer dependencies, run:\n" >&2
printf "    sudo /yuneta/bin/install-yuneta-dev-deps.sh\n" >&2
printf "    sudo /yuneta/bin/install-certbot.sh\n\n" >&2

logger -t yuneta_agent_deb "Reminder: run /yuneta/bin/install-yuneta-dev-deps.sh"
logger -t yuneta_agent_deb "Reminder: run /yuneta/bin/install-certbot.sh"

# --- Kernel tuning applied live; reboot recommended, NEVER forced ---
# The sysctl settings (core dumps, fd limits) were already applied above with
# `sysctl --system`, so a reboot is NOT required to run. Forcing one here would
# kill an unattended `curl | sh` run mid-flight — exactly what happened when the
# auto-reboot fired before the developer toolchain could install. So we only
# leave the standard reboot-required hint and recommend it; we never reboot.
# (The .rpm %post follows the same no-auto-reboot policy.)
mkdir -p /run || true
printf "reboot recommended by yuneta-agent installer (verify boot-time startup)\n" \
    >/run/reboot-required 2>/dev/null || true
echo "Yuneta Agent installed. Kernel tuning applied live (no reboot needed)."
echo "A reboot is recommended (not required) to verify the agent starts at boot:"
echo "    sudo reboot"
# --- /no forced reboot ---

exit 0

EOF
chmod 0755 "${WORKDIR}/DEBIAN/postinst"

# --- prerm (stop before upgrade/remove) ---
cat > "${WORKDIR}/DEBIAN/prerm" <<'EOF'
#!/bin/sh
#######################################################################
# prerm
# Stop the service prior to upgrade/remove (links removed in postrm)
#
# On an upgrade only the main agent stops (agent22 stays up: each can
# recover the other). On a removal the package goes, so every unit it
# brought is stopped and disabled HERE, inline: by postrm the package's
# files are gone, remove-yuneta-service.sh included, and up to 7.25.21
# that is where it was done -- agent22 was left running from a deleted
# binary, with a dangling multi-user.target.wants link.
#######################################################################
set -eu
case "${1:-}" in
    remove)
        # The jails go while their filter is still here: a purge deletes the
        # filter, and a jail that is on with no filter stops fail2ban whole
        if [ -x /usr/libexec/yuneta/yuneta-fail2ban ]; then
            timeout 120 /usr/libexec/yuneta/yuneta-fail2ban remove || true
        fi
        ;;
esac
case "${1:-}" in
    remove|deconfigure)
        if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
            systemctl disable --now yuneta_agent.service yuneta_agent22.service \
                yuneta-webserver.service yuneta-core-pattern.service >/dev/null 2>&1 || true
        fi
        ;;
esac
if command -v invoke-rc.d >/dev/null 2>&1; then
    invoke-rc.d yuneta_agent stop || true
else
    [ -x /etc/init.d/yuneta_agent ] && /etc/init.d/yuneta_agent stop || true
fi
exit 0
EOF
chmod 0755 "${WORKDIR}/DEBIAN/prerm"

# --- postrm (remove runlevel links on remove; delete init script only on purge) ---
cat > "${WORKDIR}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
#######################################################################
# postrm
# - On remove: delete SysV runlevel symlinks (keep /etc/init.d/yuneta_agent)
# - On purge: also delete /etc/init.d/yuneta_agent (conffile) if it remains
#######################################################################
set -eu
case "${1:-}" in
    remove)
        # The units were stopped and disabled by prerm (this package's
        # files are already gone): only the SysV links are left to clean
        if [ -x /usr/sbin/update-rc.d ]; then
            /usr/sbin/update-rc.d -f yuneta_agent remove >/dev/null 2>&1 || true
        fi
        if [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1; then
            systemctl daemon-reload >/dev/null 2>&1 || true
        fi
        ;;
    purge)
        # Remove runlevel symlinks (again, just in case)
        if [ -x /usr/sbin/update-rc.d ]; then
            /usr/sbin/update-rc.d -f yuneta_agent remove >/dev/null 2>&1 || true
        fi
        # Delete the init script itself only on purge
        if [ -e /etc/init.d/yuneta_agent ]; then
            rm -f /etc/init.d/yuneta_agent || true
        fi
        ;;
esac
exit 0
EOF
chmod 0755 "${WORKDIR}/DEBIAN/postrm"

# ---------- Installed-Size (KiB, payload only) ----------
# `dpkg-deb --build` does NOT compute this field — only dpkg-gencontrol does,
# and we write DEBIAN/control by hand. Without it apt reports the package as
# taking 0 bytes ("After this operation, 49.0 MB will be used" for a 294 MB
# .deb) and its disk-space check silently passes on a box that cannot hold the
# payload. Insert it BEFORE Description: that field is multi-line, so anything
# appended after it is parsed as part of the description.
SIZE_ALL_KB=$(du -sk "${WORKDIR}" | cut -f1)
SIZE_CTRL_KB=$(du -sk "${WORKDIR}/DEBIAN" | cut -f1)
INSTALLED_SIZE_KB=$((SIZE_ALL_KB - SIZE_CTRL_KB))
sed -i "/^Description:/i Installed-Size: ${INSTALLED_SIZE_KB}" "${WORKDIR}/DEBIAN/control"
echo "[i] Installed-Size: ${INSTALLED_SIZE_KB} KiB"

# ---------- Normalize permissions before building ----------
# Ensure all dirs are 0755 and clear any inherited setgid/sticky bits
find "${WORKDIR}" -type d -exec chmod 0755 {} + -exec chmod g-s {} + -exec chmod -t {} +

# No file of the package with write for the group or for others: the trees
# copied above keep the modes of the build node, and up to 7.34.57 a build
# started by the agent wrote 0777 (nginx, which root runs)
find "${WORKDIR}" -type f -perm /022 -exec chmod go-w {} +

# DEBIAN/ must be exactly 0755 (no setgid/sticky)
chmod 0755 "${WORKDIR}/DEBIAN" || true
chmod g-s  "${WORKDIR}/DEBIAN" || true
chmod -t   "${WORKDIR}/DEBIAN" || true

# All DEBIAN control files default to 0644 (maintainer scripts are made +x above)
find "${WORKDIR}/DEBIAN" -type f -print0 | xargs -0 chmod 0644
chmod 0755 "${WORKDIR}/DEBIAN/preinst" "${WORKDIR}/DEBIAN/postinst" \
           "${WORKDIR}/DEBIAN/prerm" "${WORKDIR}/DEBIAN/postrm"

# init.d script must be executable
chmod 0755 "${WORKDIR}/etc/init.d/yuneta_agent"

# ---------- Build .deb (root ownership inside package) ----------
mkdir -p "${BASE_DEST}" "${OUT_DIR}"
OUT_DEB_WORK="${BASE_DEST}/${PACKAGE}.deb"
echo "[i] Building ${OUT_DEB_WORK}"
dpkg-deb --build --root-owner-group "${WORKDIR}" "${OUT_DEB_WORK}"

# ---------- Place final artifact in ./dist ----------
FINAL_DEB="${OUT_DIR}/${PACKAGE}.deb"
mv -f "${OUT_DEB_WORK}" "${FINAL_DEB}"

echo "[✓] Final package:"
echo "    ${FINAL_DEB}"
echo
echo "Install with:"
echo "    sudo apt -y install '${FINAL_DEB}'"
