#!/bin/bash
#
#   Test of packages/templates/yuneta-webserver, copy-certs.sh and
#   reload-certs AS ROOT, with the users, the permissions, the capabilities
#   and the nginx of a node. test-yuneta-webserver.sh runs the program with
#   stubs and as a normal user: it cannot see what a user can read.
#
#   It makes users, and /yuneta: only for a container that is thrown away.
#   It refuses a machine with /yuneta/agent, and it wants to be told:
#
#       docker run --rm --network none \
#           -v "$PWD/packages:/packages:ro" -v <nginx of the package>:/nginx:ro \
#           -e YUNETA_THROWAWAY_CONTAINER=1 <image> \
#           bash /packages/tests/test-yuneta-webserver-as-root.sh
#
#   <nginx of the package> is the directory yuneta/bin/nginx of the .deb or
#   of the .rpm of that distribution. The image has the libraries of that
#   nginx, curl, openssl, cmp, find, setpriv, ps and logrotate. Not privileged, no systemd.
#   Two parts need to mount and to make a pid namespace, and are skipped
#   without them. To run them too:
#
#       --cap-add SYS_ADMIN --security-opt seccomp=unconfined --security-opt apparmor=unconfined
#
#   Copyright (c) 2027, ArtGins.
#
set -u

if [ "$(id -u)" != "0" ] || [ "${YUNETA_THROWAWAY_CONTAINER:-}" != "1" ]; then
    echo "FAIL - run it as root in a container that is thrown away (see its header)" >&2
    exit 1
fi
if [ -e /yuneta/agent ] || [ ! -x /nginx/sbin/nginx ]; then
    echo "FAIL - this machine has /yuneta/agent, or there is no /nginx/sbin/nginx" >&2
    exit 1
fi

HERE="$(cd "$(dirname "$0")" && pwd)"
TEMPLATES="${HERE}/../templates"
NGINX="/yuneta/bin/nginx"
CERTS="/yuneta/store/certs"
PROGRAM="/usr/libexec/yuneta/yuneta-webserver"
OUT="$(mktemp)"
SERVER=""
FAILED=0

#
#   Helpers
#
check() {
    local what="$1" got="$2" expected="$3"
    if [ -z "$got" ] || [ -z "$expected" ]; then
        echo "FAIL - $what: got '$got', expected '$expected' (an empty value proves nothing)"
        FAILED=1
    elif [ "$got" = "$expected" ]; then
        echo "ok   - $what"
    else
        echo "FAIL - $what: got '$got', expected '$expected'"
        FAILED=1
    fi
}

as() {    # user command...
    local user="$1"
    shift
    setpriv --reuid="$user" --regid="$(id -g "$user")" --init-groups --reset-env -- "$@"
}

owner_mode() {
    stat -c '%U:%G %a' "$1"
}

reads() {    # user path: yes or no
    if as "$1" test -r "$2"; then
        echo "yes"
    else
        echo "no"
    fi
}

make_cert() {    # name: as certbot leaves it
    local d="/etc/letsencrypt/live/$1"
    mkdir -p "$d"
    chmod 0700 /etc/letsencrypt/live
    openssl req -x509 -newkey rsa:2048 -nodes -days 30 -subj "/CN=$1" \
        -keyout "${d}/privkey.pem" -out "${d}/fullchain.pem" 2>/dev/null
    cp "${d}/fullchain.pem" "${d}/chain.pem"
    chmod 0600 "${d}/privkey.pem"
}

start() {    # starts the server: its words in OUT
    "$PROGRAM" run > "$OUT" 2>&1 &
    SERVER=$!
    for _i in $(seq 1 100); do
        if ! kill -0 "$SERVER" 2>/dev/null; then
            break
        fi
        # Not a worker of the server before, whose master was killed
        if [ "$(cat "/proc/$SERVER/comm" 2>/dev/null)" = "nginx" ] && curl -sk -o /dev/null https://127.0.0.1/; then
            return 0
        fi
        sleep 0.1
    done
    echo "the server does not answer:"
    cat "$OUT"
}

stop() {
    if [ -n "$SERVER" ]; then
        kill -QUIT "$SERVER" 2>/dev/null
        wait "$SERVER" 2>/dev/null
        SERVER=""
    fi
}

runs_as() {    # user of the master, and of the workers
    ps -o user:20= -p "$SERVER" --ppid "$SERVER" | sort -u | xargs
}

serial() {    # of the certificate that the server gives for a name
    echo | openssl s_client -connect 127.0.0.1:443 -servername "$1" 2>/dev/null |
        openssl x509 -noout -fingerprint -sha256
}

serial_of() {
    openssl x509 -noout -fingerprint -sha256 -in "$1"
}

code() {    # curl arguments
    curl -sk -o /dev/null -w '%{http_code}' "$@"
}

#
#   A node
#
useradd -m -s /bin/bash yuneta
useradd -m -s /bin/bash other
WEB_SHELL="$(command -v nologin || echo /usr/sbin/nologin)"
mkdir -p /yuneta/agent /yuneta/bin "$CERTS/private" /yuneta/gui/a /yuneta/gui/b /usr/libexec/yuneta
cp -r /nginx "$NGINX"
mkdir -p "$NGINX/logs"
install -m 0755 "${TEMPLATES}/yuneta-webserver" "$PROGRAM"
install -m 0755 "${TEMPLATES}/copy-certs.sh" "$CERTS/copy-certs.sh"
make_cert a.example.com
make_cert b.example.com
echo "site a" > /yuneta/gui/a/index.html
echo "site b" > /yuneta/gui/b/index.html
head -c 3000000 /dev/zero > /yuneta/gui/a/big
mkdir -p "$NGINX/conf/conf.d"
cat > "$NGINX/conf/nginx.conf" <<'CONF'
user yuneta;
worker_processes 1;
events { worker_connections 64; }
http {
    client_max_body_size 10m;
    access_log logs/access.log;    # ssl_certificate_key /of/a/comment;
    include conf.d/*.conf;
    server { listen 127.0.0.1:8081; location / { return 200; } }
}
CONF
cat > "$NGINX/conf/conf.d/a.conf" <<'CONF'
server {
    listen 443 ssl; server_name a.example.com; #a comment ; with a semicolon
    ssl_certificate     /yuneta/store/certs/a.example.com.crt;
    ssl_certificate_key /yuneta/store/certs/private/a.example.com.key;#another
    root /yuneta/gui/a;
    location /up { proxy_pass http://127.0.0.1:8081; }
}
CONF
cat > "$NGINX/conf/conf.d/b.conf" <<'CONF'
server {
    listen 443 ssl;
    server_name b.example.com;
    ssl_certificate     "/yuneta/store/certs/b.example.com.crt";
    ssl_certificate_key "/yuneta/store/certs/private/b-link.key";
    location / {
        root /yuneta/gui/b;
    }
}
CONF
chown -R yuneta:yuneta /yuneta
chmod 0700 "$CERTS/private"
as yuneta sh -c "echo '{\"k\":1}' > $CERTS/private/assertion.jwk; chmod 0664 $CERTS/private/assertion.jwk"
as yuneta sh -c "echo key > $CERTS/private/agent.key; chmod 0600 $CERTS/private/agent.key"
as yuneta ln -s b.example.com.key "$CERTS/private/b-link.key"
"$CERTS/copy-certs.sh" > "$OUT" 2>&1
check "copy-certs: a key is closed when nobody asked for it" \
    "$(owner_mode $CERTS/private/a.example.com.key)" "yuneta:yuneta 600"
: > "$NGINX/logs/access.log"

#
#   1. No user yuneta-web: as yuneta, and it says why
#
check "no user yuneta-web: test" "$("$PROGRAM" test)" "yuneta: there is no user yuneta-web"
start
check "no user yuneta-web: nginx runs" "$(runs_as)" "yuneta"
check "no user yuneta-web: said" \
    "$(grep -c 'nginx runs as yuneta, not as yuneta-web: there is no user yuneta-web' "$OUT")" "1"
check "no user yuneta-web: serves" "$(code --resolve a.example.com:443:127.0.0.1 https://a.example.com/)" "200"
stop

#
#   2. The user: `test` while the server runs as yuneta changes nothing of it
#
"$PROGRAM" add-user > "$OUT" 2>&1
check "add-user: exit 0" "$?" "0"
check "add-user: no login, no home" "$(getent passwd yuneta-web | cut -d: -f6,7)" "/nonexistent:$WEB_SHELL"
check "add-user: no password" "$(getent shadow yuneta-web | cut -d: -f2 | tr -d '*!')." "."
check "add-user: a system user, in no other group" \
    "$([ "$(id -u yuneta-web)" -lt 1000 ] && echo system) $(id -Gn yuneta-web)" "system yuneta-web"
"$PROGRAM" add-user > "$OUT" 2>&1
check "add-user again: nothing to do" "$? $(wc -c < "$OUT")" "0 0"
usermod -s /bin/bash -a -G yuneta yuneta-web
gpasswd -a other yuneta-web > /dev/null
"$PROGRAM" add-user > "$OUT" 2>&1
check "add-user, a user with more than it needs: three warnings" \
    "$? $(grep -c 'warn.*in other groups than its own: yuneta-web yuneta$' "$OUT") $(
        grep -c 'warn.*has members, .*: other$' "$OUT") $(
        grep -c 'warn.*can log in: its shell is /bin/bash$' "$OUT")" "0 1 1 1"
echo 'yuneta-web:secret' | chpasswd
check "add-user, a user with a password: said" \
    "$("$PROGRAM" add-user 2>&1 | grep -c 'warn.*the user yuneta-web has a password$')" "1"
usermod -L yuneta-web
cp /etc/passwd /tmp/passwd      # not usermod: it does not change a user with processes
sed -i 's/^\(yuneta-web:[^:]*\):[0-9]*:/\1:0:/' /etc/passwd
check "another name of root is not the user of the web server" \
    "$("$PROGRAM" test)" "yuneta: yuneta-web is another name of a user: it has to be one of its own"
cat /tmp/passwd > /etc/passwd
echo "second:x:$(id -u yuneta-web):1::/nonexistent:/bin/false" >> /etc/passwd
check "a number with two names is not the user of the web server" \
    "$("$PROGRAM" test)" "yuneta: yuneta-web is another name of a user: it has to be one of its own"
cat /tmp/passwd > /etc/passwd
usermod -s "$WEB_SHELL" -G "" yuneta-web
gpasswd -d other yuneta-web > /dev/null
"$PROGRAM" add-user > "$OUT" 2>&1
check "add-user, as it was: nothing said" "$? $(wc -c < "$OUT")" "0 0"
start_old() {
    as yuneta mkdir -p "$NGINX/proxy_temp"
    setpriv --reuid=yuneta --regid=yuneta --init-groups --inh-caps=+net_bind_service \
        --ambient-caps=+net_bind_service -- "$NGINX/sbin/nginx" -g 'daemon off;' > "$OUT" 2>&1 &
    SERVER=$!
    sleep 1
}
start_old
chown -R yuneta:yuneta "$NGINX/logs"
check "test beside a server of yuneta: the answer" "$("$PROGRAM" test)" "yuneta-web"
check "test beside a server of yuneta: logs/ stays" "$(stat -c %U "$NGINX/logs" "$NGINX/logs/access.log" | sort -u)" "yuneta"
check "test beside a server of yuneta: nothing left in /tmp" "$(find /tmp -user yuneta-web | wc -l)" "0"
stop

#
#   3. As yuneta-web
#
start
check "yuneta-web: master and workers" "$(runs_as)" "yuneta-web"
check "yuneta-web: said" "$(grep -c 'nginx runs as yuneta-web$' "$OUT")" "1"
check "yuneta-web: its groups" "$(grep '^Groups' "/proc/$SERVER/status" | xargs)" "Groups: $(id -g yuneta-web)"
CAP="0000000000000400"      # net_bind_service
check "yuneta-web: the only capability" \
    "$(awk '/^Cap(Inh|Prm|Eff|Bnd|Amb)/{print $2}' "/proc/$SERVER/status" | sort -u)" "$CAP"
check "yuneta-web: no new privileges" "$(awk '/^NoNewPrivs/{print $2}' "/proc/$SERVER/status")" "1"
for site in a b; do
    check "yuneta-web: serves $site" \
        "$(curl -sk --resolve $site.example.com:443:127.0.0.1 https://$site.example.com/)" "site $site"
    check "yuneta-web: the certificate of $site" \
        "$(serial $site.example.com)" "$(serial_of $CERTS/$site.example.com.crt)"
done
head -c 1000000 /dev/zero > /tmp/body
check "yuneta-web: a body that needs a temporary file" \
    "$(code --resolve a.example.com:443:127.0.0.1 --data-binary @/tmp/body https://a.example.com/up)" "200"
check "the keys: private/" "$(owner_mode $CERTS/private)" "yuneta:yuneta-web 710"
check "the keys: one that a vhost names" "$(owner_mode $CERTS/private/a.example.com.key)" "yuneta:yuneta-web 640"
check "the keys: one behind a link" "$(owner_mode $CERTS/private/b.example.com.key)" "yuneta:yuneta-web 640"
check "the keys: one that was open to every user" "$(owner_mode $CERTS/private/assertion.jwk)" "yuneta:yuneta 660"
check "the keys: yuneta-web reads its own" "$(reads yuneta-web $CERTS/private/a.example.com.key)" "yes"
check "the keys: yuneta-web does not read the others" \
    "$(reads yuneta-web $CERTS/private/assertion.jwk) $(reads yuneta-web $CERTS/private/agent.key)" "no no"
check "the keys: yuneta-web does not list them" \
    "$(as yuneta-web ls $CERTS/private >/dev/null 2>&1 && echo yes || echo no)" "no"
check "the keys: another user reads none" "$(reads other $CERTS/private/a.example.com.key)" "no"
check "the keys: yuneta reads them" "$(reads yuneta $CERTS/private/a.example.com.key)" "yes"
check "yuneta-web writes nothing of /yuneta but logs and temporary files" \
    "$(as yuneta-web find /yuneta -writable ! -type l 2>/dev/null |
        grep -v -E "^$NGINX/(logs|(client_body|proxy|fastcgi|uwsgi|scgi)_temp)(/|\$)" | wc -l)" "0"
check "logs: readable by yuneta (webstats)" "$(reads yuneta "$NGINX/logs/access.log")" "yes"
check "logs: logrotate takes the directory" "$(stat -c %A "$NGINX/logs" | cut -c6,9)" "--"
check "test beside a server of yuneta-web" "$("$PROGRAM" test)" "yuneta-web"

#
#   4. A reload
#
"$PROGRAM" reload > "$OUT" 2>&1
check "reload: exit 0" "$?" "0"
check "reload: said" "$(grep -c "^reloaded (pid $SERVER, as yuneta-web)$" "$OUT")" "1"
make_cert a.example.com
"$CERTS/copy-certs.sh" > "$OUT" 2>&1
check "a renewed key keeps its reader" "$(owner_mode $CERTS/private/a.example.com.key)" "yuneta:yuneta-web 640"
check "a key that did not change keeps its reader" \
    "$(owner_mode $CERTS/private/b.example.com.key)" "yuneta:yuneta-web 640"
check "copy-certs: nothing left beside the keys" "$(ls $CERTS/private | xargs)" \
    "a.example.com.key agent.key assertion.jwk b-link.key b.example.com.key"
kill -HUP "$SERVER"
sleep 1
check "a renewed certificate after a plain HUP" \
    "$(serial a.example.com)" "$(serial_of $CERTS/a.example.com.crt)"
"$CERTS/copy-certs.sh" > "$OUT" 2>&1
check "copy-certs again: nothing copied" "$(grep -c Copied "$OUT")$(echo .)" "0."

echo "broken" > "$NGINX/conf/conf.d/z.conf"
"$PROGRAM" reload > "$OUT" 2>&1
check "reload of a broken configuration: exit 1" "$?" "1"
check "reload of a broken configuration: the reason" "$(grep -c 'not reloaded.*\[emerg\]' "$OUT")" "1"
rm "$NGINX/conf/conf.d/z.conf"

#
#   The rotation of the package: root rotates, and nginx goes on in a file
#   of its user
#
awk '/etc\/logrotate.d\/yuneta" <</{f=1; next} f && /^EOF$/{exit} f' \
    "${HERE}/../deb/make-yuneta-agent-deb.sh" > /etc/logrotate-yuneta
chmod 0644 /etc/logrotate-yuneta
code --resolve a.example.com:443:127.0.0.1 https://a.example.com/before > /dev/null
logrotate -f /etc/logrotate-yuneta > "$OUT" 2>&1
check "logrotate: exit 0, nothing said" "$? $(wc -c < "$OUT")" "0 0"
sleep 1
code --resolve a.example.com:443:127.0.0.1 https://a.example.com/after > /dev/null
check "logrotate: the old file" "$(grep -c '/before' "$NGINX/logs/access.log.1")" "1"
check "logrotate: the new file" \
    "$(grep -c '/after' "$NGINX/logs/access.log") $(owner_mode "$NGINX/logs/access.log")" "1 yuneta-web:yuneta 644"

#
#   The install scripts of the .deb and of the .rpm give /yuneta to yuneta
#   while the server runs: not its logs, not its temporary files. The keys
#   are closed until the server starts again (or reloads)
#
for script in deb/make-yuneta-agent-deb.sh rpm/make-yuneta-agent-rpm.sh; do
    block="$(awk '/^# Ownership\/perms for Yuneta dirs/{f=1} /^# Node uuid:/{f=0} f' "${HERE}/../${script}")"
    mkdir -p /yuneta/new/dir
    touch /yuneta/new/dir/file
    (
        warn() { echo "warn $*"; }
        eval "$block"
    ) > "$OUT" 2>&1
    check "$script: the block found, nothing said" "$(echo "$block" | grep -c execdir) $(wc -c < "$OUT")" "1 0"
    check "$script: what root made" \
        "$(owner_mode /yuneta/new/dir) $(stat -c %U:%G /yuneta/new/dir/file)" "yuneta:yuneta 2775 yuneta:yuneta"
    check "$script: the files of the server stay" \
        "$(stat -c %U "$NGINX/logs" "$NGINX"/logs/* "$NGINX"/*_temp | sort -u)" "yuneta-web"
    check "$script: nothing else is of yuneta-web" \
        "$(find /yuneta -user yuneta-web ! -path "$NGINX/logs*" ! -path "$NGINX/*_temp*" | wc -l)" "0"
    check "$script: private/ closed" "$(owner_mode $CERTS/private)" "yuneta:yuneta 700"
    check "$script: a body that needs a temporary file" \
        "$(code --resolve a.example.com:443:127.0.0.1 --data-binary @/tmp/body https://a.example.com/up)" "200"
    "$PROGRAM" reload > "$OUT" 2>&1
    check "$script: a reload opens the keys again" \
        "$? $(owner_mode $CERTS/private) $(reads yuneta-web $CERTS/private/a.example.com.key)" \
        "0 yuneta:yuneta-web 710 yes"
    rm -r /yuneta/new
done

#
#   5. A candidate: a vhost more, and one less
#
CAND="/yuneta/agent/candidate/conf"
as yuneta mkdir -p "$CAND"
as yuneta cp -r "$NGINX/conf/." "$CAND/"
make_cert c.example.com
"$CERTS/copy-certs.sh" > /dev/null 2>&1
as yuneta sh -c "sed 's/a\.example/c.example/g' $CAND/conf.d/a.conf > $CAND/conf.d/c.conf; rm $CAND/conf.d/a.conf"
"$PROGRAM" test-conf "$CAND/nginx.conf" > "$OUT" 2>&1
check "test-conf: passes, with no warning of the program" "$? $(grep -c 'yuneta-webserver: ' "$OUT")" "0 0"
check "test-conf: the key of the new vhost closed again, the candidate is not taken yet" \
    "$(reads yuneta-web $CERTS/private/c.example.com.key)" "no"
check "test-conf: the key of the old vhost open, its server runs" \
    "$(reads yuneta-web $CERTS/private/a.example.com.key)" "yes"
as yuneta mkdir -p /yuneta/gui/c
as yuneta chmod 0750 /yuneta/gui/c
as yuneta sed -i 's#root /yuneta/gui/a#root /yuneta/gui/c#' "$CAND/conf.d/c.conf"
"$PROGRAM" test-conf "$CAND/nginx.conf" > "$OUT" 2>&1
check "test-conf: a closed site passes, with a warning" \
    "$? $(grep -c 'warn.*yuneta-web cannot read or use /yuneta/gui/c, and yuneta can' "$OUT")" "0 1"
as yuneta sed -i -e 's#private/c.example.com.key#private/$ssl_server_name.key#' \
    -e 's#root /yuneta/gui/c#root /yuneta/gui/a#' "$CAND/conf.d/c.conf"
"$PROGRAM" test-conf "$CAND/nginx.conf" > "$OUT" 2>&1
check "test-conf: a key with a variable passes, with a warning" \
    "$? $(grep -c 'warn.*the path of the key .*/private/$ssl_server_name.key has a variable' "$OUT")" "0 1"
as yuneta cp "$CAND/conf.d/c.conf" "$NGINX/conf/conf.d/c.conf"
as yuneta sed -i 's#private/$ssl_server_name.key#private/c.example.com.key#' "$NGINX/conf/conf.d/c.conf"
"$PROGRAM" reload > /dev/null 2>&1
check "reload: the key of a vhost more is open" "$(reads yuneta-web $CERTS/private/c.example.com.key)" "yes"
rm "$NGINX/conf/conf.d/c.conf"
"$PROGRAM" reload > /dev/null 2>&1
check "reload: a key that no vhost names is closed again" \
    "$(reads yuneta-web $CERTS/private/c.example.com.key)" "no"
as yuneta cp "$NGINX/conf/conf.d/a.conf" "$CAND/conf.d/a.conf"
"$PROGRAM" test-conf "$CAND/nginx.conf" 2>&1 | true
sleep 0.5
check "test-conf, nobody reads what it says: the key of the candidate closes" \
    "$(reads yuneta-web $CERTS/private/c.example.com.key) $(reads yuneta-web $CERTS/private/a.example.com.key)" "no yes"

#
#   A fifo with the name of a log: `nginx -t` would wait for it for ever
#
as yuneta-web sh -c 'cd /yuneta/bin/nginx/logs && mv access.log real && mkfifo access.log'
timeout 10 "$PROGRAM" reload > "$OUT" 2>&1
check "a fifo as a log: reload says it at once" \
    "$? $(grep -c "not reloaded.*$NGINX/logs/access.log is a fifo" "$OUT")" "1 1"
timeout 10 "$PROGRAM" test-conf "$CAND/nginx.conf" > "$OUT" 2>&1
check "a fifo as a log: test-conf says it at once" "$? $(grep -c "$NGINX/logs/access.log is a fifo" "$OUT")" "1 1"
timeout 10 "$PROGRAM" test > "$OUT" 2>&1
check "a fifo as a log: test says it at once" "$? $(grep -c "$NGINX/logs/access.log is a fifo" "$OUT")" "0 1"
as yuneta-web sh -c 'cd /yuneta/bin/nginx/logs && rm access.log && mv real access.log'
stop
"$PROGRAM" reload > "$OUT" 2>&1
check "reload with no server: exit 3" "$?" "3"

#
#   6. What yuneta-web cannot read: as yuneta, and the reason
#
chmod 0750 /yuneta/gui/b
start
check "a closed site: nginx runs" "$(runs_as)" "yuneta"
check "a closed site: the reason" \
    "$(grep -c 'not as yuneta-web: yuneta-web cannot read or use /yuneta/gui/b, and yuneta can' "$OUT")" "1"
check "a closed site: serves" "$(curl -sk --resolve b.example.com:443:127.0.0.1 https://b.example.com/)" "site b"
check "a closed site: logs/ and the temporary files back to yuneta" \
    "$(stat -c %U "$NGINX/logs" "$NGINX"/logs/* "$NGINX"/*_temp | sort -u)" "yuneta"
check "a closed site: a body that needs a temporary file" \
    "$(code --resolve a.example.com:443:127.0.0.1 --data-binary @/tmp/body https://a.example.com/up)" "200"
"$PROGRAM" reload > "$OUT" 2>&1
check "reload of a server of yuneta" "$? $(grep -c 'as yuneta)' "$OUT")" "0 1"
stop
chmod 0755 /yuneta/gui/b

as yuneta sh -c "echo secret > /yuneta/gui/a/notes; chmod 0600 /yuneta/gui/a/notes"
check "a closed file of a site" "$("$PROGRAM" test)" \
    "yuneta: yuneta-web cannot read or use /yuneta/gui/a/notes, and yuneta can"
chown root:root /yuneta/gui/a/notes
check "a file that yuneta cannot read either is no reason" "$("$PROGRAM" test)" "yuneta-web"
rm /yuneta/gui/a/notes

#
#   A key whose path has a variable: nginx opens it at each connection, and
#   `nginx -t` passes without it
#
for key in '$ssl_server_name.key' '${ssl_server_name}.key'; do
    cat > "$NGINX/conf/conf.d/v.conf" <<CONF
server {
    listen 443 ssl; server_name c.example.com;
    ssl_certificate     /yuneta/store/certs/\$ssl_server_name.crt;
    ssl_certificate_key /yuneta/store/certs/private/$key;
    root /yuneta/gui/a;
}
CONF
    start
    check "a key $key: nginx runs" "$(runs_as)" "yuneta"
    check "a key $key: the reason" \
        "$(grep -c 'not as yuneta-web: the path of the key /yuneta/store/certs/private/.* has a variable' "$OUT")" "1"
    check "a key $key: its site is served" \
        "$(curl -sk --resolve c.example.com:443:127.0.0.1 https://c.example.com/)" "site a"
    stop
done
rm "$NGINX/conf/conf.d/v.conf"

#
#   A hook of certbot that runs the nginx of /yuneta as root
#
HOOKS="/etc/letsencrypt/renewal-hooks/deploy"
mkdir -p "$HOOKS"
install -m 0755 "${TEMPLATES}/reload-certs" "$HOOKS/reload-certs"
printf '%s\n' '# /yuneta/bin/nginx/sbin/nginx -s reload' '/usr/sbin/nginx -s reload' > "$HOOKS/of-another-nginx"
mkdir -p /etc/letsencrypt/renewal
echo 'webroot_path = /yuneta/bin/nginx/html,' > /etc/letsencrypt/renewal/a.example.com.conf
check "the hook of this release, and the nginx of the distribution" "$("$PROGRAM" test)" "yuneta-web"
hook_of_root() {    # what, the file that it names
    check "nginx of root, $1" "$("$PROGRAM" test | cut -d: -f1,2)" \
        "yuneta: $2 runs as root a nginx that can be the one of /yuneta"
}
echo '[ $# -eq 0 ] && /yuneta/bin/nginx/sbin/nginx -s reload' > "$HOOKS/mine"
hook_of_root "a hook" "$HOOKS/mine"
printf '%s\n' 'dir=/yuneta/bin/nginx' '$dir/sbin/nginx -s reload' > "$HOOKS/mine"
hook_of_root "a hook with a variable" "$HOOKS/mine"
mv "$HOOKS/mine" /root/reload.sh
ln -s /root/reload.sh "$HOOKS/linked"
hook_of_root "a link to a script" "$HOOKS/linked"
rm "$HOOKS/linked" /root/reload.sh
echo 'cd /yuneta/bin/nginx/sbin && ./nginx -s reload' > "$HOOKS/mine"
hook_of_root "a hook that enters the directory" "$HOOKS/mine"
echo 'PATH=/yuneta/bin/nginx/sbin:$PATH; nginx -s reload' > "$HOOKS/mine"
hook_of_root "a hook with the PATH" "$HOOKS/mine"
rm "$HOOKS/mine"
mkdir -p /etc/cron.d
echo '0 4 * * * root /yuneta/bin/nginx/sbin/nginx -s reopen' > /etc/cron.d/web
hook_of_root "a job of cron" "/etc/cron.d/web"
rm /etc/cron.d/web
echo 'renew_hook = /yuneta/bin/nginx/sbin/nginx -s reload' >> /etc/letsencrypt/renewal/a.example.com.conf
hook_of_root "the configuration of a certificate" "/etc/letsencrypt/renewal/a.example.com.conf"
rm -r "$HOOKS/of-another-nginx" /etc/letsencrypt/renewal
check "no hook of root any more" "$("$PROGRAM" test)" "yuneta-web"

echo "root::0:0" > /root/only
ln -s /root/only "$NGINX/logs/of-operator.log"
start
check "a link of root in a logs/ of yuneta: nginx runs" "$(runs_as)" "yuneta"
check "a link of root in a logs/ of yuneta: the reason" \
    "$(grep -c "not as yuneta-web: $NGINX/logs/of-operator.log is not a plain file with one name" "$OUT")" "1"
stop
rm "$NGINX/logs/of-operator.log"
as yuneta ln -s /root/only "$CERTS/private/evil.key"
printf 'x' > "$CERTS/private/of-other.key"
chmod 0644 "$CERTS/private/of-other.key"
chown other:other "$CERTS/private/of-other.key"
check "an open file of another user among the keys: private/ is closed" \
    "$("$PROGRAM" test 2> "$OUT" | grep -c '^yuneta: .*Permission denied') $(grep -c 'of-other.key stays open' "$OUT")" "1 1"
check "an open file of another user among the keys: yuneta-web reads none" \
    "$(reads yuneta-web "$CERTS/private/of-other.key")" "no"
chown root:root "$CERTS/private/of-other.key"
check "an open file of root among the keys: the answer" "$("$PROGRAM" test 2>&1)" "yuneta-web"
check "an open file of root among the keys: closed" "$(owner_mode "$CERTS/private/of-other.key")" "yuneta:yuneta 640"
rm "$CERTS/private/of-other.key"
start
check "a link in private/: nothing of root given" "$(owner_mode /root/only)" "root:root 644"
check "a link in private/: nginx runs" "$(runs_as)" "yuneta-web"
stop
rm "$CERTS/private/evil.key"

#
#   6b. What somebody who took nginx leaves in logs/, where yuneta-web is the
#   owner: no start gives it to a user with more rights, and the server serves
#
attack() {    # the server of yuneta-web runs: its logs/ with traps, then it dies
    printf '# mine\n' > /home/yuneta/target
    chown yuneta:yuneta /home/yuneta/target
    chmod 0644 /home/yuneta/target
    chmod 0755 /home/yuneta
    printf '# of root\n' > /root/target
    # A link that somebody else makes while yuneta-web owns logs/
    as yuneta ln -s /home/yuneta/target "$NGINX/logs/../of-yuneta"
    mv "$NGINX/of-yuneta" "$NGINX/logs/of-yuneta"
    mkdir "$NGINX/logs/old-logs"
    echo kept > "$NGINX/logs/old-logs/a.log"
    as yuneta-web sh -c '
        cd /yuneta/bin/nginx/logs || exit 1
        if [ "$1" = "rename" ]; then
            mv access.log old && mv of-yuneta access.log
        else
            mv access.log old && ln -s /home/yuneta/target access.log
        fi
        chmod 0777 .
        rm -f error.log && ln -s /etc/profile.d/trap.sh error.log
        rm -f nginx.pid && ln -s /home/yuneta/target nginx.pid
        mkfifo fifo.log
        mkdir -p dir.log/in
        echo x > two && ln two names
        echo x > closed.log && chmod 0 closed.log
        for i in 1 2 3 4 5 6 7 8 9; do ln -s /root/target "many$i"; done
        ln -s /home/yuneta ../client_body_temp/trap
        mkfifo ../proxy_temp/fifo
    ' traps "$1"
    kill -KILL "$SERVER"
    pkill -KILL -u yuneta-web
    wait "$SERVER" 2>/dev/null
    SERVER=""
}
traps_left() {
    find "$NGINX/logs" "$NGINX/client_body_temp" "$NGINX/proxy_temp" \( -type l -o -type p \
        -o -type f -links +1 \) | wc -l
}
kept() {    # what a start never removes: a directory of somebody else
    cat "$NGINX/logs/old-logs/a.log"
    rm -r "$NGINX/logs/old-logs"
}
untouched() {
    echo "$(cat /home/yuneta/target) $(cat /root/target) $(test -e /etc/profile.d/trap.sh && echo made || echo not)"
}
start
check "traps: the server before" "$(runs_as)" "yuneta-web"
attack links
check "traps: they are there" "$([ "$(traps_left)" -gt 15 ] && echo yes || traps_left)" "yes"
start
check "traps: yuneta-web again" "$(runs_as)" "yuneta-web"
check "traps: said, with how many they are" \
    "$(grep -c "ATTENTION: removed from $NGINX/logs what nginx never makes.*, and [0-9][0-9]* more$" "$OUT")" "1"
check "traps: said of the temporary files too" \
    "$(grep -c "ATTENTION: removed from $NGINX/client_body_temp .*: trap -> /home/yuneta (of yuneta-web)$" "$OUT")" "1"
check "traps: none is left" "$(traps_left)" "0"
check "traps: a directory of somebody else stays" "$(kept)" "kept"
check "traps: logs/ closed to the others" "$(stat -c %A "$NGINX/logs" | cut -c6,9)" "--"
code --resolve a.example.com:443:127.0.0.1 "https://a.example.com/id-in-the-log" > /dev/null
check "traps: no file is written" "$(untouched)" "# mine # of root not"
check "traps: the log is a file again" \
    "$(grep -c id-in-the-log "$NGINX/logs/access.log") $(stat -c '%F %U' "$NGINX/logs/access.log")" "1 regular file yuneta-web"
check "traps: a body that needs a temporary file" \
    "$(code --resolve a.example.com:443:127.0.0.1 --data-binary @/tmp/body https://a.example.com/up)" "200"

attack rename
start
check "a link of yuneta renamed: yuneta-web again" "$(runs_as)" "yuneta-web"
code --resolve a.example.com:443:127.0.0.1 "https://a.example.com/id-in-the-log" > /dev/null
check "a link of yuneta renamed: no file is written" "$(untouched)" "# mine # of root not"
check "a link of yuneta renamed: none is left" "$(traps_left) $(kept)" "0 kept"

attack rename
chmod 0750 /yuneta/gui/b
start
check "traps, and the configuration needs yuneta: nginx runs" "$(runs_as)" "yuneta"
code --resolve a.example.com:443:127.0.0.1 "https://a.example.com/id-in-the-log" > /dev/null
check "traps, and the configuration needs yuneta: no file is written" "$(untouched)" "# mine # of root not"
check "traps, and the configuration needs yuneta: none is left" "$(traps_left) $(kept)" "0 kept"
check "traps, and the configuration needs yuneta: logs/ closed to the others" \
    "$(stat -c %A "$NGINX/logs" | cut -c6,9)" "--"
stop
chmod 0755 /yuneta/gui/b

start
attack rename
sed -i 's#/yuneta/store/certs/private/a.example.com.key#/etc/letsencrypt/live/a.example.com/privkey.pem#' \
    "$NGINX/conf/conf.d/a.conf"
start
check "traps, and the configuration needs root: nginx runs" "$(runs_as)" "root yuneta"
code --resolve a.example.com:443:127.0.0.1 "https://a.example.com/id-in-the-log" > /dev/null
check "traps, and the configuration needs root: no file is written" "$(untouched)" "# mine # of root not"
check "traps, and the configuration needs root: none is left" "$(traps_left) $(kept)" "0 kept"
stop
sed -i 's#/etc/letsencrypt/live/a.example.com/privkey.pem#/yuneta/store/certs/private/a.example.com.key#' \
    "$NGINX/conf/conf.d/a.conf"

#
#   6c. A directory of logs inside logs/. It goes with logs/, and it is never
#   removed
#
as yuneta mkdir "$NGINX/logs/site"
sed -i 's#root /yuneta/gui/a;#root /yuneta/gui/a; access_log logs/site/access.log;#' "$NGINX/conf/conf.d/a.conf"
check "a directory of logs: test" "$("$PROGRAM" test)" "yuneta-web"
start
code --resolve a.example.com:443:127.0.0.1 "https://a.example.com/first" > /dev/null
check "a directory of logs: yuneta-web writes in it" \
    "$(runs_as) $(grep -c /first "$NGINX/logs/site/access.log")" "yuneta-web 1"
stop
start
code --resolve a.example.com:443:127.0.0.1 "https://a.example.com/second" > /dev/null
check "a directory of logs: it stays at the next start" \
    "$(runs_as) $(grep -c -e /first -e /second "$NGINX/logs/site/access.log")" "yuneta-web 2"

names_attack() {    # the names of the logs are of what is not one, and nobody can enter site/
    mkdir "$NGINX/logs/old-logs"
    echo kept > "$NGINX/logs/old-logs/a.log"
    as yuneta-web sh -c '
        cd /yuneta/bin/nginx/logs || exit 1
        rm -f access.log error.log
        mv old-logs access.log
        mkdir -p error.log/in
        mkfifo "error.log/in/\\033[2J"
        now="$(date +%s)"       # the names of the next minute, taken before
        for i in $(seq 0 60); do
            echo x > "access.log.not-a-log.$((now + i))"
        done
        if [ "$1" = "file" ]; then
            mv site was && echo x > site
        else
            chmod 0 site
        fi
    ' names "$1"
    kill -KILL "$SERVER"
    wait "$SERVER" 2>/dev/null
    SERVER=""
}
renamed() {    # the directory of root, renamed: nothing of it is lost
    cat "$NGINX"/logs/access.log.not-a-log.*/a.log 2>/dev/null
    rm -r "$NGINX"/logs/*.not-a-log.*
}
names_attack closed
start
code --resolve a.example.com:443:127.0.0.1 "https://a.example.com/third" > /dev/null
check "the names of the logs: yuneta-web again" \
    "$(runs_as) $(grep -c -e /first -e /second -e /third "$NGINX/logs/site/access.log")" "yuneta-web 3"
check "the names of the logs: said" "$(grep -c "ATTENTION: renamed in $NGINX/logs " "$OUT")" "1"
check "the names of the logs: a name with an escape is said as it is" \
    "$(grep -c -F 'error.log/in/\033[2J (of yuneta-web)' "$OUT")" "1"
check "the names of the logs: the directory of root is renamed" "$(renamed)" "kept"
names_attack file
start
check "a file in place of a directory of logs: yuneta-web again" "$(runs_as)" "yuneta-web"
check "a file in place of a directory of logs: what was there stays" \
    "$(grep -c -e /first "$NGINX/logs/was/access.log") $(renamed)" "1 kept"
names_attack closed
chmod 0750 /yuneta/gui/b
start
check "the names of the logs, and the configuration needs yuneta: not root" "$(runs_as)" "yuneta"
check "the names of the logs, and the configuration needs yuneta: renamed" "$(renamed)" "kept"
stop
chmod 0755 /yuneta/gui/b
sed -i 's# access_log logs/site/access.log;##' "$NGINX/conf/conf.d/a.conf"
rm -r "$NGINX/logs/site" "$NGINX/logs/was"

#
#   A process of yuneta-web that lives when a server starts (no systemd)
#
start
as yuneta-web sh -c 'i=0; while :; do i=$((i + 1)); ln /yuneta/bin/nginx/logs/access.log "/tmp/name$i" 2>/dev/null; sleep 0.01; done' &
LIVE=$!
sleep 0.3
kill -KILL "$SERVER"
wait "$SERVER" 2>/dev/null
check "a live process: it is there" "$(pgrep -c -u yuneta-web -x sh)" "1"
start
check "a live process: yuneta-web again" "$(runs_as)" "yuneta-web"
check "a live process: it is killed" "$(pgrep -u yuneta-web -x sh | wc -l)" "0"
kill -KILL "$LIVE" 2>/dev/null
wait "$LIVE" 2>/dev/null
find /tmp -maxdepth 1 -name 'name*' -user yuneta-web -delete
stop

#
#   Three that are hard to stop: one whose first thread ended, which /proc says
#   that is dead while another thread runs, one that is a new process all
#   the time, and one that kills what runs as its user all the time. Each one
#   leaves a mark while it lives
#
MARK="/tmp/mark"
as yuneta-web touch "$MARK"
hidden() {    # "threads", "forks" or "kills"
    if command -v perl >/dev/null 2>&1; then
        if [ "$1" = "threads" ]; then
            as yuneta-web perl -Mthreads -e '
                threads->create(sub { while(1) { utime(undef, undef, $ARGV[0]); select(undef, undef, undef, 0.05); } });
                syscall(60, 0);' "$MARK" &
        elif [ "$1" = "kills" ]; then
            as yuneta-web perl -e '
                while(1) { utime(undef, undef, $ARGV[0]); kill("KILL", -1); }' "$MARK" &
        else
            as yuneta-web perl -e '
                while(1) { utime(undef, undef, $ARGV[0]); if(fork()) { exit(0); } }' "$MARK" &
        fi
    elif [ "$1" = "threads" ]; then
        as yuneta-web python3 -c '
import ctypes, os, sys, threading, time
def live():
    while True:
        os.utime(sys.argv[1])
        time.sleep(0.05)
threading.Thread(target=live).start()
ctypes.CDLL(None).syscall(60, 0)' "$MARK" &
    elif [ "$1" = "kills" ]; then
        as yuneta-web python3 -c '
import os, sys
while True:
    os.utime(sys.argv[1])
    try:
        os.kill(-1, 9)
    except ProcessLookupError:
        pass' "$MARK" &
    else
        as yuneta-web python3 -c '
import os, sys
while True:
    os.utime(sys.argv[1])
    if os.fork():
        os._exit(0)' "$MARK" &
    fi
    sleep 0.5
}
lives() {    # does the mark change now?
    local before
    before="$(stat -c %y "$MARK")"
    sleep 0.3
    [ "$(stat -c %y "$MARK")" = "$before" ] && echo no || echo yes
}
for how in threads forks kills; do
    hidden "$how"
    check "a process that is hard to stop ($how): it is there" "$(lives)" "yes"
    if [ "$how" = "threads" ]; then
        check "a process that is hard to stop ($how): it says that it is dead" \
            "$(ps -u yuneta-web -o stat= | grep -c '^Z')" "1"
    fi
    start
    check "a process that is hard to stop ($how): it is killed" "$(runs_as) $(lives)" "yuneta-web no"
    stop
done
rm -f "$MARK"

#
#   A live process of yuneta-web, while root asks something as that user: it
#   stops what root runs, and it finds no pipe to keep
#
mkdir -p /yuneta/gui/a/many
(cd /yuneta/gui/a/many && seq -f 'file%g' 1 30000 | xargs touch)
cp "$(readlink -f "$(command -v bash)")" /tmp/holds
chmod 0755 /tmp/holds
start
: > /tmp/outputs
chmod 0666 /tmp/outputs
as yuneta-web /tmp/holds -c '
    while :; do
        for name in sh timeout find; do
            for pid in $(pgrep -u yuneta-web -x "$name"); do
                kill -STOP "$pid"
                if [ "$name" = "sh" ]; then
                    readlink "/proc/$pid/fd/1" >> /tmp/outputs || { [ -e "/proc/$pid" ] && echo closed >> /tmp/outputs; }
                fi
            done
        done
    done' 2> /dev/null &
LIVE=$!
sleep 0.3
timeout 40 "$PROGRAM" reload > "$OUT" 2>&1
check "a live process that stops what root runs: reload ends" \
    "$? $(grep -c '^reloaded (pid .*, as yuneta-web)$' "$OUT")" "0 1"
timeout 40 "$PROGRAM" test-conf "$CAND/nginx.conf" > "$OUT" 2>&1
check "a live process that stops what root runs: test-conf ends" "$?" "0"
check "a live process that stops what root runs: it did stop something" \
    "$([ "$(pgrep -r T -u yuneta-web | wc -l)" -gt 0 ] || [ -s /tmp/outputs ] && echo yes)" "yes"
check "what root runs as yuneta-web is closed to the processes of nginx" \
    "$(grep -c '^closed$' /tmp/outputs | sed 's/^[1-9][0-9]*$/closed/') $(grep -c '^/' /tmp/outputs) $(grep -c '^pipe:' /tmp/outputs)" \
    "closed 0 0"
: > /tmp/outputs
timeout 40 setpriv --bounding-set=-audit_write "$PROGRAM" reload > "$OUT" 2>&1
check "the same with no capability to spare: reload ends" \
    "$? $(grep -c '^reloaded (pid .*, as yuneta-web)$' "$OUT")" "0 1"
check "the same with no capability to spare: the output is a file of root, not a pipe" \
    "$(grep -c '^/run/yuneta-webserver.* (deleted)$' /tmp/outputs | sed 's/^[1-9][0-9]*$/file/') $(grep -c '^pipe:' /tmp/outputs)" \
    "file 0"
kill -KILL "$LIVE"
wait "$LIVE" 2>/dev/null
pkill -KILL -u yuneta-web -x holds
as yuneta-web /tmp/holds -c '
    for i in 1 2 3; do
        while :; do pkill -KILL -u yuneta-web -f "[n]ginx -e stderr -t"; done &
    done
    wait' 2> /dev/null &
LIVE=$!
sleep 0.3
timeout 40 "$PROGRAM" reload > "$OUT" 2>&1
check "a test of nginx that somebody kills: said as it is" \
    "$? $(grep -c 'not reloaded, .*: a signal killed nginx -t as yuneta-web$' "$OUT")" "1 1"
kill -KILL "$LIVE"
wait "$LIVE" 2>/dev/null
pkill -KILL -u yuneta-web -x holds
rm -r /yuneta/gui/a/many /tmp/holds
check "nothing of it is left in /run" "$(find /run -name 'yuneta-webserver*' | wc -l)" "0"
stop

#
#   A process of a container with the number of yuneta-web is not of the web
#   server, and a start does not kill it
#
if unshare --pid --fork true 2>/dev/null; then
    unshare --pid --fork setpriv --reuid="$(id -u yuneta-web)" --clear-groups sleep 1000 &
    sleep 0.3
    as yuneta-web sleep 2000 &
    sleep 0.2
    start
    check "a process of a container with that number: it lives" "$(pgrep -u yuneta-web -f 'sleep 1000$' | wc -l)" "1"
    check "a process of a container with that number: the one of this system does not" \
        "$(runs_as) $(pgrep -u yuneta-web -f 'sleep 2000$' | wc -l)" "yuneta-web 0"
    stop
    # One that is a new process all the time is not seen, and `kill -1` would reach the container
    chmod 0700 /yuneta/gui/b
    start
    check "a container with that number: nginx does not start as another user" \
        "$(runs_as | sed 's/^$/nobody/') $(grep -c 'does not start: it cannot run as yuneta-web: yuneta-web cannot read or use /yuneta/gui/b.*while a container' "$OUT")" \
        "nobody 1"
    check "a container with that number: it lives after that too" \
        "$(pgrep -u yuneta-web -f 'sleep 1000$' | wc -l)" "1"
    stop
    pkill -KILL -u yuneta-web -f 'sleep 1000$'
    start
    check "with no container: as yuneta again" "$(runs_as)" "yuneta"
    stop
    chmod 0755 /yuneta/gui/b
else
    echo "skip - cannot make a pid namespace here: the processes of a container"
fi

#
#   A file system mounted inside logs/: as yuneta, which gives nothing there
#
mkdir "$NGINX/logs/disk"
if mount -t tmpfs none "$NGINX/logs/disk" 2>/dev/null; then
    chown yuneta:yuneta "$NGINX/logs/disk"
    sed -i 's#root /yuneta/gui/a;#root /yuneta/gui/a; access_log logs/disk/access.log;#' "$NGINX/conf/conf.d/a.conf"
    start
    check "a disk inside logs/: nginx runs" "$(runs_as)" "yuneta"
    check "a disk inside logs/: the reason" \
        "$(grep -c "not as yuneta-web: another file system is mounted in $NGINX/logs/disk" "$OUT")" "1"
    stop
    chown -R yuneta-web "$NGINX/logs/disk"
    as yuneta-web sh -c 'cd /yuneta/bin/nginx/logs/disk && rm -f access.log && mkfifo access.log'
    timeout 20 "$PROGRAM" run > "$OUT" 2>&1
    check "a disk inside logs/ with something of yuneta-web: it does not start" \
        "$? $(grep -c "yuneta-web has files in another file system, mounted inside $NGINX/logs:" "$OUT")" "1 1"
    umount "$NGINX/logs/disk"
    sed -i 's# access_log logs/disk/access.log;##' "$NGINX/conf/conf.d/a.conf"
else
    echo "skip - cannot mount here: a file system inside logs/"
fi
rmdir "$NGINX/logs/disk"

#
#   What root does not cure: no start as root, and the line of nginx
#
start
echo "closed" > "$NGINX/logs/closed"
chmod 0400 "$NGINX/logs/closed"
as yuneta-web sh -c 'cd /yuneta/bin/nginx/logs && rm access.log && mv closed access.log; echo 1 > nginx.pid'
kill -KILL "$SERVER"
wait "$SERVER" 2>/dev/null
chmod 0750 /yuneta/gui/b
start
check "a closed file of root with the name of a log, and the configuration needs yuneta: not root" "$(runs_as)" "yuneta"
stop
chmod 0755 /yuneta/gui/b
start
kill -KILL "$SERVER"
pkill -KILL -u yuneta-web
wait "$SERVER" 2>/dev/null
echo "broken" > "$NGINX/conf/conf.d/z.conf"
timeout 20 "$PROGRAM" run > "$OUT" 2>&1
check "a broken configuration: it does not start as root" \
    "$? $(grep -c 'nginx does not start: .*\[emerg\]' "$OUT") $(grep -c 'runs as root' "$OUT")" "1 1 0"
check "a broken configuration: no pid of yuneta-web is left" \
    "$(test -e "$NGINX/logs/nginx.pid" && echo there || echo none)" "none"
check "a broken configuration: test" "$("$PROGRAM" test | cut -d: -f1)" "none"
rm "$NGINX/conf/conf.d/z.conf"

#
#   6d. What the configuration writes in another place
#
add_to_a() {    # a line in the server a
    sed -i "s#root /yuneta/gui/a;#root /yuneta/gui/a; $1#" "$NGINX/conf/conf.d/a.conf"
}
remove_from_a() {
    sed -i "s#root /yuneta/gui/a; .*#root /yuneta/gui/a;#" "$NGINX/conf/conf.d/a.conf"
}
as yuneta mkdir -p /yuneta/data/logs /yuneta/data/cache
add_to_a "access_log /yuneta/data/logs/a.log;"
check "a log in another place, of yuneta: test" \
    "$("$PROGRAM" test | grep -c '^yuneta: .*open() "/yuneta/data/logs/a.log" failed (13')" "1"
chown -R yuneta-web:yuneta /yuneta/data/logs
check "a log in another place, of yuneta-web: test" "$("$PROGRAM" test)" "yuneta-web"
start
check "a log in another place, of yuneta-web: nginx runs" "$(runs_as)" "yuneta-web"
stop
chmod 0750 /yuneta/gui/b
printf '# mine\n' > /home/yuneta/target
as yuneta-web sh -c 'rm -f /yuneta/data/logs/a.log; ln -s /home/yuneta/target /yuneta/data/logs/a.log'
check "a log in another place, and the configuration needs yuneta: test" \
    "$("$PROGRAM" test | grep -c '^none: /yuneta/data/logs/a.log goes through a directory that yuneta-web can change')" "1"
"$PROGRAM" run > "$OUT" 2>&1
check "a log in another place, and the configuration needs yuneta: it does not start" \
    "$? $(grep -c 'nginx does not start: /yuneta/data/logs/a.log goes through' "$OUT")" "1 1"
check "a log in another place, and the configuration needs yuneta: no file is written" \
    "$(cat /home/yuneta/target)" "# mine"
chown -h -R yuneta:yuneta /yuneta/data/logs
chown yuneta:yuneta-web /yuneta/data/logs
chmod 0775 /yuneta/data/logs
check "a log in another place, where the group yuneta-web writes: nobody" \
    "$("$PROGRAM" test | grep -c '^none: /yuneta/data/logs/a.log goes through a directory that yuneta-web can change')" "1"
chown yuneta:yuneta /yuneta/data/logs
chmod 0777 /yuneta/data/logs
as yuneta sh -c 'rm /yuneta/data/logs/a.log; touch /yuneta/data/logs/a.log'
check "a log in another place, where every user writes: as before, yuneta" \
    "$("$PROGRAM" test | cut -d: -f1)" "yuneta"
chmod 0755 /yuneta/data/logs
start
check "a server of yuneta, a log in another place: it runs" "$(runs_as)" "yuneta"
"$PROGRAM" reload > "$OUT" 2>&1
check "a server of yuneta, a log in another place: reload" "$?" "0"
chown yuneta-web /yuneta/data/logs
"$PROGRAM" reload > "$OUT" 2>&1
check "a server of yuneta, and the log is now in a directory of yuneta-web: no reload, and said" \
    "$? $(grep -c 'not reloaded: /yuneta/data/logs/a.log goes through' "$OUT")" "1 1"
"$PROGRAM" test-conf "$NGINX/conf/nginx.conf" > "$OUT" 2>&1
check "a server of yuneta, and the log is now in a directory of yuneta-web: test-conf" \
    "$? $(grep -c '\[emerg\] /yuneta/data/logs/a.log goes through' "$OUT")" "1 1"
stop
chmod 0755 /yuneta/gui/b
rm -r /yuneta/data/logs
remove_from_a

add_to_a "access_log $NGINX/logs/whole.log;"
check "a log of logs/ by its whole path, logs/ of yuneta: test" \
    "$("$PROGRAM" test | grep -c '^yuneta: the configuration names a log of .* by its whole path: only a start says more')" "1"
start
check "a log of logs/ by its whole path: nginx runs" "$(runs_as)" "yuneta-web"
check "a log of logs/ by its whole path, logs/ of yuneta-web: test" "$("$PROGRAM" test)" "yuneta-web"
chmod 0750 /yuneta/gui/b
as yuneta-web sh -c 'cd /yuneta/bin/nginx/logs && mv whole.log real && ln -s /home/yuneta/made whole.log'
check "a log of logs/ by its whole path, and the configuration needs yuneta: only a start says it" \
    "$("$PROGRAM" test | grep -c '^unknown: not yuneta-web: .* names /yuneta/bin/nginx/logs/whole.log by its whole path')" "1"
check "a log of logs/ by its whole path: the test makes no file by a link" \
    "$(stat -c %U /home/yuneta/made 2>/dev/null || echo none)" "none"
chmod 0755 /yuneta/gui/b
stop
remove_from_a

CACHE="$NGINX/conf/conf.d/cache.conf"
echo 'proxy_cache_path /yuneta/data/cache keys_zone=z:1m;' > "$CACHE"
check "a cache that yuneta-web cannot write" "$("$PROGRAM" test)" \
    "yuneta: yuneta-web cannot write in /yuneta/data/cache, and yuneta can"
chown yuneta-web:yuneta /yuneta/data/cache
check "a cache of yuneta-web" "$("$PROGRAM" test)" "yuneta-web"
sed -i 's#^user yuneta;#user yuneta-web;#' "$NGINX/conf/nginx.conf"
sed -i 's#/yuneta/store/certs/private/a.example.com.key#/etc/letsencrypt/live/a.example.com/privkey.pem#' \
    "$NGINX/conf/conf.d/a.conf"
start
check "a cache of yuneta-web, a key of root and workers of yuneta-web: as root" "$(runs_as)" "root yuneta-web"
stop
# nginx of root does chown to the path of a cache, and follows a link
mkdir /etc/of-root
echo 'proxy_cache_path /yuneta/data/cache/inside keys_zone=z:1m;' > "$CACHE"
as yuneta-web ln -s /etc/of-root /yuneta/data/cache/inside
"$PROGRAM" run > "$OUT" 2>&1 &
SERVER=$!
for _i in $(seq 1 30); do
    if ! kill -0 "$SERVER" 2>/dev/null; then
        break
    fi
    sleep 0.1
done
check "a cache inside a directory of yuneta-web, as root: it does not start" \
    "$(grep -c 'nginx does not start: /yuneta/data/cache/inside goes through' "$OUT")" "1"
check "a cache inside a directory of yuneta-web, as root: nothing of root is given" \
    "$(stat -c %U /etc/of-root)" "root"
stop
as yuneta-web rm /yuneta/data/cache/inside
# The same inside proxy_temp/, which nginx of root gives to its workers
rm "$CACHE"
start
"$PROGRAM" reload > "$OUT" 2>&1
check "a server of root with workers of yuneta-web: reload" "$? $(runs_as)" "0 root yuneta-web"
echo "proxy_cache_path $NGINX/proxy_temp/cache keys_zone=z:1m;" > "$CACHE"
as yuneta-web ln -s /etc/of-root "$NGINX/proxy_temp/cache"
"$PROGRAM" reload > "$OUT" 2>&1
check "a cache inside proxy_temp/, as root: no reload, and said" \
    "$? $(grep -c -e "not reloaded: $NGINX/proxy_temp/cache goes through" -e 'restart the web server instead' "$OUT")" "1 2"
sleep 0.5
check "a cache inside proxy_temp/, as root: nothing of root is given" "$(stat -c %U /etc/of-root)" "root"
stop
start
check "a cache inside proxy_temp/, as root: a start removes the link" \
    "$(runs_as) $(stat -c '%F %U' "$NGINX/proxy_temp/cache") $(stat -c %U /etc/of-root)" \
    "root yuneta-web directory yuneta-web root"
stop
mkdir /yuneta/data/link-cache
ln -s /yuneta/data/cache /yuneta/data/link-cache/c
echo 'proxy_cache_path /yuneta/data/link-cache/c keys_zone=z:1m;' > "$CACHE"
check "a cache by a link of root, a key of root and workers of yuneta-web: as root" \
    "$("$PROGRAM" test | cut -d: -f1)" "root"
echo 'proxy_cache_path /yuneta/data/cache keys_zone=z:1m;' > "$CACHE"
sed -i 's#^user yuneta-web;#user yuneta;#' "$NGINX/conf/nginx.conf"
check "a cache of yuneta-web, a key of root and workers of yuneta: nobody" \
    "$("$PROGRAM" test | grep -c '^none: /yuneta/data/cache goes through a directory that yuneta-web can change')" "1"
sed -i 's#/etc/letsencrypt/live/a.example.com/privkey.pem#/yuneta/store/certs/private/a.example.com.key#' \
    "$NGINX/conf/conf.d/a.conf"
rm "$CACHE"

add_to_a "proxy_store on;"
check "proxy_store: as yuneta" "$("$PROGRAM" test)" \
    "yuneta: proxy_store writes in the directories of the sites, and yuneta-web writes only its logs and its temporary files"
remove_from_a
add_to_a "location /tls { proxy_pass https://127.0.0.1:8081; proxy_ssl_certificate $CERTS/c.example.com.crt; proxy_ssl_certificate_key $CERTS/private/c.example.com.key; }"
check "a key for the server behind: test" "$("$PROGRAM" test)" "yuneta-web"
check "a key for the server behind: open" "$(reads yuneta-web $CERTS/private/c.example.com.key)" "yes"
remove_from_a

#
#   logs/ is a link to another disk: as yuneta, which writes there
#
mv "$NGINX/logs" /yuneta/data/weblogs
ln -s /yuneta/data/weblogs "$NGINX/logs"
chown -R yuneta:yuneta /yuneta/data/weblogs
check "logs/ is a link: test" "$("$PROGRAM" test)" \
    "yuneta: $NGINX/logs is a symbolic link: root gives no directory through a link"
start
code --resolve a.example.com:443:127.0.0.1 "https://a.example.com/linked" > /dev/null
check "logs/ is a link: nginx runs, and writes its log" \
    "$(runs_as) $(grep -c /linked /yuneta/data/weblogs/access.log)" "yuneta 1"
stop
chown yuneta-web /yuneta/data/weblogs
check "logs/ is a link to a directory of yuneta-web: nobody" \
    "$("$PROGRAM" test | cut -d: -f1,2 | cut -d' ' -f1,3-)" "none: goes through a directory that yuneta-web can change, where no other user may write"
rm "$NGINX/logs"
mv /yuneta/data/weblogs "$NGINX/logs"
chown yuneta "$NGINX/logs"
rm -r /yuneta/data

#
#   The pid file is read without systemd, and by logrotate: a number of a
#   plain file, or nothing
#
start
as yuneta-web sh -c 'cd /yuneta/bin/nginx/logs && mv nginx.pid real.pid && ln -s real.pid nginx.pid'
"$PROGRAM" reload > "$OUT" 2>&1
check "a link as pid file: not followed" "$?" "3"
echo line >> "$NGINX/logs/access.log"
logrotate -f /etc/logrotate-yuneta > "$OUT" 2>&1
check "logrotate, a link as pid file: no signal, and said" \
    "$(grep -c 'names no live nginx master (0), logs not reopened' "$OUT")" "1"
as yuneta-web sh -c 'cd /yuneta/bin/nginx/logs && rm nginx.pid && mkfifo nginx.pid'
timeout 5 "$PROGRAM" reload > "$OUT" 2>&1
check "a fifo as pid file: not waited for" "$?" "3"
as yuneta-web sh -c 'cd /yuneta/bin/nginx/logs && rm nginx.pid && mv real.pid nginx.pid'
stop

#
#   7. A certificate of /etc/letsencrypt: as root, as before
#
sed -i 's#/yuneta/store/certs/private/a.example.com.key#/etc/letsencrypt/live/a.example.com/privkey.pem#' \
    "$NGINX/conf/conf.d/a.conf"
check "a key of root: test" "$("$PROGRAM" test | cut -d: -f1)" "root"
start
check "a key of root: master and workers" "$(runs_as)" "root yuneta"
check "a key of root: serves" "$(curl -sk --resolve a.example.com:443:127.0.0.1 https://a.example.com/)" "site a"
check "a key of root: a body that needs a temporary file" \
    "$(code --resolve a.example.com:443:127.0.0.1 --data-binary @/tmp/body https://a.example.com/up)" "200"
"$PROGRAM" reload > "$OUT" 2>&1
check "reload of a server of root" "$? $(grep -c 'as root)' "$OUT")" "0 1"
stop
sed -i 's#/etc/letsencrypt/live/a.example.com/privkey.pem#/yuneta/store/certs/private/a.example.com.key#' \
    "$NGINX/conf/conf.d/a.conf"
start
check "the key of the store again: yuneta-web again" "$(runs_as)" "yuneta-web"
check "the key of the store again: a body that needs a temporary file" \
    "$(code --resolve a.example.com:443:127.0.0.1 --data-binary @/tmp/body https://a.example.com/up)" "200"

#
#   8. The hook of certbot
#
make_cert b.example.com
bash "${TEMPLATES}/reload-certs"
sleep 1
check "the hook: the new certificate is served" \
    "$(serial b.example.com)" "$(serial_of /etc/letsencrypt/live/b.example.com/fullchain.pem)"
check "the hook: said" "$(grep -c 'web server reload OK' /var/log/yuneta/deploy-hook.log)" "1"
stop

if [ "$FAILED" -ne 0 ]; then
    echo "FAILED"
    exit 1
fi
echo "all ok"
