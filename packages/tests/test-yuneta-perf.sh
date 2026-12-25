#!/bin/bash
#
#   Test of make-yuneta-perf.sh, the packager of the benchmarks, in a fake
#   tree of the SDK with small files in the place of the programs. It makes
#   the .deb (with dpkg-deb) and the .rpm (with rpmbuild), each one when this
#   machine has the tool, and reads them. Runs as a NORMAL user.
#
#   What it pins: the package has the programs that the install_manifest.txt
#   of performance/c/* and utils/c/test-static name, in outputs/bin of
#   /yuneta/development/yunetas, and nothing else of outputs/bin; it has no
#   scripts, and gives way to a yuneta-agent that still has these files; a
#   benchmark built and not installed stops it. And the two packagers of the
#   agent take out of their payload each program that this one packs.
#
#   Copyright (c) 2026, ArtGins.
#
set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
PACKAGES="$(dirname "$HERE")"
WORK="$(mktemp -d)" || exit 1
trap 'rm -rf "$WORK"' EXIT
FAILED=0
check() {       # what, got, expected
    if [ "$2" = "$3" ]; then
        echo "ok   - $1"
    else
        echo "FAIL - $1: got '$2', expected '$3'"
        FAILED=1
    fi
}

#
#   The fake tree: two benchmarks and static_binary_test installed, and a
#   program of a project in the same outputs/bin
#
T="$WORK/tree"
mkdir -p "$T/packages/deb" "$T/packages/rpm" "$T/outputs/bin"
cp "$PACKAGES/make-yuneta-perf.sh" "$T/packages/"
echo "YUNETA_VERSION=9.8.7" > "$T/YUNETA_VERSION"
echo "1" > "$T/RELEASE"
echo license > "$T/LICENSE.txt"
echo notices > "$T/THIRD-PARTY-NOTICES"
for f in perf_one perf_two static_binary_test app_of_a_project; do
    printf '#!/bin/sh\necho %s\n' "$f" > "$T/outputs/bin/$f"
    chmod 0775 "$T/outputs/bin/$f"
done
manifest() {    # module directory, program
    mkdir -p "$T/$1/build"
    printf '%s' "$T/outputs/bin/$2" > "$T/$1/build/install_manifest.txt"
}
manifest performance/c/perf_one perf_one
manifest performance/c/perf_two perf_two
manifest utils/c/test-static static_binary_test
BIN=/yuneta/development/yunetas/outputs/bin
PROGRAMS="$BIN/perf_one $BIN/perf_two $BIN/static_binary_test "

#
#   The .deb
#
if command -v dpkg-deb > /dev/null; then
    "$T/packages/make-yuneta-perf.sh" deb > "$WORK/deb.log" 2>&1 || cat "$WORK/deb.log"
    DEB="$T/packages/deb/dist/yuneta-perf-9.8.7-1-$(dpkg --print-architecture).deb"
    check ".deb: its programs" \
        "$(dpkg-deb -c "$DEB" | awk '$1 ~ /^-/ {print substr($6, 2)}' | grep "^$BIN/" | sort | tr '\n' ' ')" "$PROGRAMS"
    check ".deb: root owns them, and only root writes them" \
        "$(dpkg-deb -c "$DEB" | awk '$6 ~ /outputs\/bin\/perf_/ {print $1, $2}' | sort -u)" "-rwxr-xr-x root/root"
    check ".deb: its name and version" \
        "$(dpkg-deb -f "$DEB" Package) $(dpkg-deb -f "$DEB" Version)" "yuneta-perf 9.8.7-1"
    check ".deb: it takes the files over from an old yuneta-agent" \
        "$(dpkg-deb -f "$DEB" Breaks)|$(dpkg-deb -f "$DEB" Replaces)" "yuneta-agent (<< 7.37.2)|yuneta-agent (<< 7.37.2)"
    mkdir "$WORK/control"
    dpkg-deb -e "$DEB" "$WORK/control"
    check ".deb: no scripts" "$(ls "$WORK/control")" "control"
else
    echo "skip - .deb: no dpkg-deb on this machine"
fi

#
#   The .rpm
#
if command -v rpmbuild > /dev/null; then
    "$T/packages/make-yuneta-perf.sh" rpm > "$WORK/rpm.log" 2>&1 || cat "$WORK/rpm.log"
    RPM="$(ls "$T"/packages/rpm/dist/yuneta-perf-9.8.7-1*.rpm 2>/dev/null | head -n1)"
    check ".rpm: its programs, and nothing else of /yuneta" \
        "$(rpm -qlp "$RPM" 2>/dev/null | grep '^/yuneta' | sort | tr '\n' ' ')" "$PROGRAMS"
    check ".rpm: its name and version" \
        "$(rpm -qp --qf '%{NAME} %{VERSION}' "$RPM" 2>/dev/null)" "yuneta-perf 9.8.7"
    check ".rpm: it does not install over an old yuneta-agent" \
        "$(rpm -qp --conflicts "$RPM" 2>/dev/null)" "yuneta-agent < 7.37.2"
    check ".rpm: no scripts" "$(rpm -qp --scripts "$RPM" 2>/dev/null)" ""
else
    echo "skip - .rpm: no rpmbuild on this machine"
fi

#
#   A benchmark that is not installed stops it
#
rm "$T/utils/c/test-static/build/install_manifest.txt"
if command -v dpkg-deb > /dev/null; then
    "$T/packages/make-yuneta-perf.sh" deb > "$WORK/missing.log" 2>&1
    check "a benchmark not installed stops it" "$?" "2"
fi
"$T/packages/make-yuneta-perf.sh" > /dev/null 2>&1
check "no format: usage" "$?" "1"

#
#   The packagers of the agent: the block that strips the payload, run over
#   a payload with the names of the real benchmarks
#
for format in deb rpm; do
    script="$PACKAGES/$format/make-yuneta-agent-$format.sh"
    payload="$WORK/payload-$format"
    mkdir -p "$payload/yuneta/development/yunetas/outputs/bin" "$payload/yuneta/development/yunetas/outputs/yunos"
    for f in perf_mqtt perf_tcps_test4 static_binary_test stress_x ycommand; do
        touch "$payload/yuneta/development/yunetas/outputs/bin/$f"
    done
    sed -n '/^# Strip the lab programs from the payload/,/static_binary_test$/p' "$script" > "$WORK/strip-$format.sh"
    WORKDIR="$payload" STAGE="$payload" bash "$WORK/strip-$format.sh"
    check "the agent's .$format keeps the rest and none of them" \
        "$(ls "$payload/yuneta/development/yunetas/outputs/bin")" "ycommand"
done

if [ "$FAILED" -ne 0 ]; then
    echo "TEST FAILED"
    exit 1
fi
echo "TEST PASSED"
