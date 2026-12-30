#!/bin/bash
#
#   Test of the cut of packages/templates/yuneta-fail2ban against a real
#   firewall: a ban ends the connection that the address has open.
#
#   It runs as a NORMAL user, in a network of its own (`unshare -rnm`): a
#   server and a client that speak all the time, in two namespaces, and the
#   rules of a node with firewalld, where the ban comes after an accept of the
#   established connections. The action is the one that the program writes, and
#   the fail2ban of this machine runs it.
#
#   The server speaks first here. That is what `conntrack -D` alone does not
#   cut: its next packet makes the entry again.
#
#   Needs ss, nft, conntrack, ip, unshare and fail2ban. When one is not there,
#   it says it and tests nothing.
#
#   PROGRAM=<path> tests another copy of the program.
#
#   Copyright (c) 2026, ArtGins.
#
set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
PROGRAM="${PROGRAM:-${HERE}/../templates/yuneta-fail2ban}"
export PATH="$PATH:/usr/sbin:/sbin"

for tool in ss nft conntrack ip unshare fail2ban-python python3; do
    if ! command -v "$tool" >/dev/null; then
        echo "skip - no $tool in this machine: nothing is tested"
        exit 0
    fi
done

if [ "${1:-}" != "--inside" ]; then
    if ! unshare -rnm true 2>/dev/null; then
        echo "skip - this machine does not let a user make a network of its own: nothing is tested"
        exit 0
    fi
    if ! WORK="$(mktemp -d)" || [ -z "$WORK" ] || [ ! -d "$WORK" ]; then
        echo "FAIL - cannot create a work directory" >&2
        exit 1
    fi
    trap 'rm -rf "$WORK"' EXIT
    FAILED=0
    for family in 4 6 mapped; do
        if ! unshare -rnm "$0" --inside "$family" "$WORK"; then
            FAILED=1
        fi
    done
    if [ "$FAILED" -ne 0 ]; then
        echo "FAILED"
        exit 1
    fi
    echo "all tests passed"
    exit 0
fi

#
#   Inside: root of a network of its own. Not of this machine: it puts
#   addresses and rules, and it mounts over /run
#
if [ "$(readlink /proc/self/ns/net)" = "$(readlink /proc/1/ns/net 2>/dev/null)" ]; then
    echo "FAIL - --inside is for the test itself, in a network of its own" >&2
    exit 1
fi
FAMILY="$2"
WORK="$3"
OUT="${WORK}/${FAMILY}.log"
FAILED=0

check() {
    local what="$1" got="$2" expected="$3"
    if [ "$got" = "$expected" ]; then
        echo "ok   - $what"
    else
        echo "FAIL - $what: got '$got', expected '$expected'"
        sed 's/^/       | /' "$OUT"
        FAILED=1
    fi
}

SERVER=10.9.0.1
CLIENT=10.9.0.2
SADDR="ip saddr"
if [ "$FAMILY" = "6" ]; then
    SERVER=fd09::1
    CLIENT=fd09::2
    SADDR="ip6 saddr"
fi

mount -t tmpfs none /run
ip netns add client
ip link set lo up
ip link add v0 type veth peer name v1 netns client
ip addr add "10.9.0.1/24" dev v0
ip addr add "fd09::1/64" dev v0 nodad
ip link set v0 up
ip -n client addr add "10.9.0.2/24" dev v1
ip -n client addr add "fd09::2/64" dev v1 nodad
ip -n client link set v1 up
nft -f - <<'RULES'
table inet firewalld_like {
    chain input {
        type filter hook input priority 10; policy accept;
        ct state established,related accept
        jump deny
    }
    chain deny {
    }
}
RULES

cat > "${WORK}/peer.py" <<'PY'
import socket
import sys
import threading
import time

PORT = 8080


def log(*args):
    print(*args, flush=True)


def server(family):
    if family == "4":
        sock = socket.socket(socket.AF_INET)
        address = "0.0.0.0"
    else:
        sock = socket.socket(socket.AF_INET6)
        address = "::"
    sock.bind((address, PORT))
    sock.listen(5)

    def talk(conn):
        try:
            while True:
                conn.sendall(b"tick\n")
                time.sleep(0.05)
        except OSError:
            log("server: the socket is gone")

    def hear(conn):
        try:
            while conn.recv(100):
                log("request")
        except OSError:
            pass

    while True:
        conn, _ = sock.accept()
        log("server: a connection")
        threading.Thread(target=talk, args=(conn,), daemon=True).start()
        threading.Thread(target=hear, args=(conn,), daemon=True).start()


def client(address):
    conn = socket.create_connection((address, PORT))
    conn.settimeout(0.05)
    end = time.time() + 4
    cut = False
    while time.time() < end and not cut:
        try:
            conn.sendall(b"GET\n")
            wait = time.time() + 0.2
            while time.time() < wait:
                try:
                    if not conn.recv(1000):
                        cut = True
                        break
                except TimeoutError:
                    pass
        except OSError:
            cut = True
    log("client: cut" if cut else "client: still there")
    try:
        socket.create_connection((address, PORT), timeout=2)
        log("client: a new connection is accepted")
    except OSError:
        log("client: a new connection is refused")


if sys.argv[1] == "server":
    server(sys.argv[2])
else:
    client(sys.argv[2])
PY

#
#   The action, as fail2ban reads it and runs it
#
cat > "${WORK}/ban.py" <<'PY'
import logging
import os
import sys

from fail2ban.client.actionreader import ActionReader
from fail2ban.server.action import CommandAction

logging.basicConfig(level=logging.ERROR, stream=sys.stderr)
work, address = sys.argv[1:3]
reader = ActionReader("yuneta-cut-open-connections", "test", {}, basedir=work)
if not reader.read():
    sys.exit("fail2ban cannot read the action")
reader.getOptions({})
options = reader.getCombined()
action = CommandAction(None, "test")
action.actionban = options["actionban"]
try:
    action.ban({"ip": address})
except Exception as error:
    sys.exit(f"fail2ban: {error}")
PY
mkdir -p "${WORK}/action.d"
sed -n '/^write_cut_action() {/,/^}/p' "$PROGRAM" > "${WORK}/writer.sh"
WRITTEN_BY="Written by the test"
. "${WORK}/writer.sh"
write_cut_action "${WORK}/action.d/yuneta-cut-open-connections.conf"

cut_with_the_action() {
    fail2ban-python "${WORK}/ban.py" "$WORK" "$CLIENT" >> "$OUT" 2>&1
}

: > "$OUT"
python3 "${WORK}/peer.py" server "$FAMILY" >> "$OUT" 2>&1 &
SERVER_PID=$!
sleep 0.5
ip netns exec client python3 "${WORK}/peer.py" client "$SERVER" >> "$OUT" 2>&1 &
CLIENT_PID=$!
sleep 1
nft add rule inet firewalld_like deny $SADDR "$CLIENT" reject
sleep 0.5
echo "-- the cut" >> "$OUT"
BEFORE="$(grep -c '^request' "$OUT")"
RC=0
cut_with_the_action || RC=$?
check "$FAMILY: the action answers with no error" "$RC" "0"
wait "$CLIENT_PID"
sleep 0.3       # the server sees it in its next write
check "$FAMILY: there were requests before the cut" "$([ "$BEFORE" -gt 2 ] && echo yes)" "yes"
check "$FAMILY: the open connection is cut" "$(grep -c '^client: cut' "$OUT")" "1"
check "$FAMILY: the server knows it" "$(grep -c '^server: the socket is gone' "$OUT")" "1"
check "$FAMILY: a new one is refused" "$(grep -c '^client: a new connection is refused' "$OUT")" "1"
RC=0
cut_with_the_action || RC=$?
check "$FAMILY: with no connection open, it is no error" "$RC" "0"
kill "$SERVER_PID"
exit "$FAILED"
