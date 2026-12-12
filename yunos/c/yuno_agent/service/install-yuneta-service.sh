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
