#!/bin/bash
#
#   The yuno dba_postgres compiles, links and starts. No configuration of the
#   SDK builds it (CONFIG_DBA_POSTGRES is in no menu), so without this test
#   nobody sees when it stops to link.
#
#   Usage: run_test.sh <directory of the yuno> <libyunetas-module-postgres.a>
#   Exit 77 (skipped) when this machine cannot build it, saying why.
#
#   Copyright (c) 2027, ArtGins.
#   All Rights Reserved.
#
SOURCE="$1"
MODULE="$2"
skip() {
    echo "SKIPPED: $1"
    exit 77
}
fail() {
    echo "TEST FAILED: $1"
    exit 1
}
[ -f "$MODULE" ] || skip "no module postgres in this SDK (CONFIG_MODULE_POSTGRES)"
echo '#include <libpq-fe.h>' | cc -I/usr/include/postgresql -I/usr/include/pgsql -E - >/dev/null 2>&1 \
    || skip "no headers of libpq (libpq-dev, libpq-devel)"

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

if ! { cmake -S "$SOURCE" -B "$WORK" -DCONFIG_DBA_POSTGRES=ON && cmake --build "$WORK" -j2; } > "$WORK/out" 2>&1; then
    tail -40 "$WORK/out"
    fail "it does not build"
fi
if grep -E "warning:" "$WORK/out"; then
    fail "it builds with warnings"
fi
YUNO="$WORK/dba_postgres"
[ -x "$YUNO" ] || fail "the build leaves no yuno"

#
#   libpq brings the OpenSSL of the distribution. The one of the SDK is inside
#   of the yuno, and libpq must not find its symbols.
#
SEEN=$(nm -D --defined-only "$YUNO" | grep -cE " (SSL|EVP|CRYPTO|X509)_")
[ "$SEEN" -eq 0 ] || fail "$SEEN symbols of the OpenSSL of the SDK are seen by libpq"

ROLE=$("$YUNO" --print-role 2>&1) || fail "it does not start: $ROLE"
echo "$ROLE" | grep -q "dba_postgres" || fail "its role is not its own: $ROLE"

echo "TEST PASSED: dba_postgres builds, links and starts"
