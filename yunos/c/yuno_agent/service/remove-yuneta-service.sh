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
