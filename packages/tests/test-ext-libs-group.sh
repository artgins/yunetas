#!/bin/bash
#
#   Test of open_to_group (kernel/c/linux-ext-libs/repos2clone.sh), the last
#   step of configure-libs.sh: the directories that the user made are of the
#   group yuneta, setgid and writable by it, and a directory that the user
#   cannot enter (the *_temp of a running nginx) does not stop the build.
#   It works in a directory of its own. Runs as a NORMAL user, member of the
#   group yuneta.
#
#   Copyright (c) 2026, ArtGins.
#
set -u

if [ "$(id -u)" = "0" ]; then
    echo "FAIL - run it as a normal user, not as root" >&2
    exit 1
fi
if ! id -nG | tr ' ' '\n' | grep -qx yuneta; then
    echo "FAIL - run it as a member of the group yuneta" >&2
    exit 1
fi

HERE="$(cd "$(dirname "$0")" && pwd)"
LIBS="${HERE}/../../kernel/c/linux-ext-libs"
if ! WORK="$(mktemp -d)" || [ -z "$WORK" ] || [ ! -d "$WORK" ]; then
    echo "FAIL - cannot create a work directory" >&2
    exit 1
fi
trap 'chmod -R u+rwx "$WORK"; rm -rf "$WORK"' EXIT

FAILED=0
check() {
    if [ "$2" = "$3" ]; then
        echo "ok   - $1"
    else
        echo "FAIL - $1: got '$2', expected '$3'"
        FAILED=1
    fi
}

OWN_GROUP="$(id -gn)"
mkdir -p "$WORK/lib/include" "$WORK/lib/private" "$WORK/lib/a_temp/inside" "$WORK/lib/z_last"
touch "$WORK/lib/include/a.h"
chgrp -R "$OWN_GROUP" "$WORK/lib"
find "$WORK/lib" -type d -exec chmod 0755 {} +
chmod g-s "$WORK/lib" "$WORK/lib/include" "$WORK/lib/z_last"
chmod 0644 "$WORK/lib/include/a.h"
chmod 0700 "$WORK/lib/private"
chmod 0000 "$WORK/lib/a_temp"

OUTPUT="$(cd "$LIBS" && bash -c 'set -e; source ./repos2clone.sh; open_to_group "$@"; echo went-on' _ "$WORK/lib" "$WORK/none" 2>&1)"
check "a closed directory does not stop the build, and nothing is said" "$OUTPUT" "went-on"
for d in lib lib/include lib/z_last; do
    check "$d: open to the group" "$(stat -c '%a %G' "$WORK/$d")" "2775 yuneta"
done
check "a directory closed to the group stays closed" "$(stat -c '%A' "$WORK/lib/private" | cut -c1-6)" "drwx--"
check "the closed directory is as it was" "$(stat -c '%a %G' "$WORK/lib/a_temp")" "0 $OWN_GROUP"
check "a file keeps its mode" "$(stat -c '%a %G' "$WORK/lib/include/a.h")" "644 yuneta"

mkdir "$WORK/bin" "$WORK/other"
printf '#!/bin/sh\nexit 1\n' > "$WORK/bin/chmod"
"$(command -v chmod)" 0755 "$WORK/bin/chmod" "$WORK/other"
OUTPUT="$(cd "$LIBS" && PATH="$WORK/bin:$PATH" bash -c 'set -e; source ./repos2clone.sh; open_to_group "$@"; echo went-on' _ "$WORK/other" 2>&1)"
check "a failure does not stop the build" "$(echo "$OUTPUT" | tail -1)" "went-on"
check "a failure is said" "$(echo "$OUTPUT" | grep -c 'were not opened to the group yuneta')" "1"

if [ "$FAILED" -ne 0 ]; then
    echo "SOME CHECKS FAILED"
    exit 1
fi
echo "PASSED"
