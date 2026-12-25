#!/usr/bin/env bash
#######################################################################
#               make-yuneta-perf.sh
#######################################################################
#   Make the package `yuneta-perf`: the benchmarks of the SDK (perf_*) and
#   static_binary_test, for the arch of this machine. They are static
#   programs, to measure a machine by hand: no yuno and no build needs them.
#   Up to 7.37.1 they were in the package of the agent, 470 MB of its disk
#   on every node and a good part of its download.
#
#   Usage:
#       packages/make-yuneta-perf.sh <deb|rpm>
#
#   It packs what `yunetas build` installed: the files under outputs/ that
#   the install_manifest.txt of performance/c/* and utils/c/test-static name.
#   They go to the same place as before, outputs/bin of the SDK:
#
#       packages/deb/dist/yuneta-perf-<version>-<release>-<arch>.deb
#       packages/rpm/dist/yuneta-perf-<version>-<release>[.<dist>].<arch>.rpm
#
#   The release workflow makes it and uploads it. `yunetas package` does not
#   make it, and the package commands of the agents (install-package, the
#   store) take yuneta-agent only: install it by hand, with apt or dnf. It
#   needs no other package, and has no scripts.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
#######################################################################
set -euo pipefail
umask 022

PROJECT="yuneta-perf"
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd -P)"
YUNETAS_BASE="$(dirname "${SCRIPT_DIR}")"

FORMAT="${1:-}"
case "${FORMAT}" in
    deb)
        TOOL=dpkg-deb
        ;;
    rpm)
        TOOL=rpmbuild
        ;;
    *)
        echo "Usage: $0 <deb|rpm>" >&2
        exit 1
        ;;
esac
if ! command -v "${TOOL}" > /dev/null; then
    echo "[-] ${TOOL} not found" >&2
    exit 3
fi

#-----------------------------------------------------#
#   Version and release, as the wrappers of the agent
#-----------------------------------------------------#
VERSION="$(sed -n 's/^[[:space:]]*YUNETA_VERSION[[:space:]]*=[[:space:]]*\([^[:space:]#]*\).*/\1/p' \
    "${YUNETAS_BASE}/YUNETA_VERSION" | head -n1)"
RELEASE="$(sed -n '1s/^[[:space:]]*\([0-9]*\).*/\1/p' "${YUNETAS_BASE}/RELEASE")"
if [ -z "${VERSION}" ] || [ -z "${RELEASE}" ]; then
    echo "[-] Cannot read YUNETA_VERSION ('${VERSION}') or RELEASE ('${RELEASE}')" >&2
    exit 1
fi

#-----------------------------------------------------#
#   Stage
#-----------------------------------------------------#
WORKDIR="${SCRIPT_DIR}/${FORMAT}/build/perf"
STAGE="${WORKDIR}/stage"
OUT_DIR="${SCRIPT_DIR}/${FORMAT}/dist"
SDK="/yuneta/development/yunetas"       # where every node has its SDK
rm -rf "${WORKDIR}"
mkdir -p "${STAGE}" "${OUT_DIR}"

FILES=()
for manifest in "${YUNETAS_BASE}"/performance/c/*/build/install_manifest.txt \
        "${YUNETAS_BASE}/utils/c/test-static/build/install_manifest.txt"; do
    if [ ! -f "${manifest}" ]; then
        echo "[-] No ${manifest}: run 'yunetas build' before packaging" >&2
        exit 2
    fi
    # || [ -n ]: CMake writes the manifest with no newline after its last line
    while IFS= read -r f || [ -n "${f}" ]; do
        case "${f}" in
            "${YUNETAS_BASE}/outputs/"*)
                rel="${f#"${YUNETAS_BASE}/"}"
                install -D -m 0755 "${f}" "${STAGE}${SDK}/${rel}"
                FILES+=("${SDK}/${rel}")
                ;;
        esac
    done < "${manifest}"
done
if [ "${#FILES[@]}" -eq 0 ]; then
    echo "[-] No benchmark is installed in ${YUNETAS_BASE}/outputs" >&2
    exit 2
fi
echo "[i] ${PROJECT} ${VERSION}-${RELEASE}: ${#FILES[@]} programs"

SUMMARY="Benchmarks of Yuneta"
DESCRIPTION="The benchmarks of the Yuneta SDK (perf_*) and static_binary_test: static
programs to measure a machine, in ${SDK}/outputs/bin."

#-----------------------------------------------------#
#   .deb
#-----------------------------------------------------#
if [ "${FORMAT}" = deb ]; then
    ARCH="$(dpkg --print-architecture)"
    DOC="${STAGE}/usr/share/doc/${PROJECT}"
    install -D -m 0644 "${YUNETAS_BASE}/LICENSE.txt"         "${DOC}/copyright"
    install -D -m 0644 "${YUNETAS_BASE}/THIRD-PARTY-NOTICES" "${DOC}/THIRD-PARTY-NOTICES"
    SIZE_KB="$(du -sk "${STAGE}" | cut -f1)"
    mkdir -p "${STAGE}/DEBIAN"
    #   Breaks and Replaces: up to 7.37.1 the package of the agent had these
    #   same files
    cat > "${STAGE}/DEBIAN/control" <<CONTROL_EOF
Package: ${PROJECT}
Version: ${VERSION}-${RELEASE}
Section: utils
Priority: optional
Architecture: ${ARCH}
Homepage: https://yuneta.io
Maintainer: ArtGins S.L. <support@artgins.com>
Breaks: yuneta-agent (<< 7.37.2)
Replaces: yuneta-agent (<< 7.37.2)
Installed-Size: ${SIZE_KB}
Description: ${SUMMARY}
$(printf '%s\n' "${DESCRIPTION}" | sed 's/^/ /')
CONTROL_EOF
    find "${STAGE}" -type d -exec chmod 0755 {} + -exec chmod g-s {} +
    FINAL="${OUT_DIR}/${PROJECT}-${VERSION}-${RELEASE}-${ARCH}.deb"
    dpkg-deb --build --root-owner-group "${STAGE}" "${FINAL}"
    echo "[✓] ${FINAL}"
    exit 0
fi

#-----------------------------------------------------#
#   .rpm
#-----------------------------------------------------#
ARCH="$(uname -m)"
LICENSES="${STAGE}/usr/share/licenses/${PROJECT}"
install -D -m 0644 "${YUNETAS_BASE}/LICENSE.txt"         "${LICENSES}/LICENSE.txt"
install -D -m 0644 "${YUNETAS_BASE}/THIRD-PARTY-NOTICES" "${LICENSES}/THIRD-PARTY-NOTICES"
RPMTOP="${WORKDIR}/rpmbuild"
RPM_VERSION="${VERSION//-/\~}"          # rpm takes no '-' in a version
mkdir -p "${RPMTOP}"/{BUILD,RPMS,SOURCES,SPECS,SRPMS}
SPEC="${RPMTOP}/SPECS/${PROJECT}.spec"
cat > "${SPEC}" <<SPEC_EOF
%global __os_install_post %{nil}
%global _build_id_links none
%global debug_package %{nil}

Name:           ${PROJECT}
Version:        ${RPM_VERSION}
Release:        ${RELEASE}%{?dist}
Summary:        ${SUMMARY}
License:        MIT AND Apache-2.0 AND BSD-2-Clause AND BSD-3-Clause AND ISC AND LGPL-2.1-or-later AND MPL-2.0 AND X11 AND curl
URL:            https://yuneta.io
AutoReqProv:    no
# Up to 7.37.1 the package of the agent had these same files
Conflicts:      yuneta-agent < 7.37.2

%description
${DESCRIPTION}

%install
rm -rf %{buildroot}
mkdir -p %{buildroot}
cp -a ${STAGE}/. %{buildroot}/

%files
%defattr(-,root,root,-)
%dir /usr/share/licenses/${PROJECT}
%license /usr/share/licenses/${PROJECT}/LICENSE.txt
%license /usr/share/licenses/${PROJECT}/THIRD-PARTY-NOTICES
$(printf '%s\n' "${FILES[@]}")
SPEC_EOF
rpmbuild -bb --define "_topdir ${RPMTOP}" --target "${ARCH}" "${SPEC}"
BUILT="$(find "${RPMTOP}/RPMS" -type f -name '*.rpm' | head -n1)"
if [ -z "${BUILT}" ]; then
    echo "[-] No .rpm produced under ${RPMTOP}/RPMS" >&2
    exit 4
fi
FINAL="${OUT_DIR}/$(basename "${BUILT}")"
cp -f "${BUILT}" "${FINAL}"
echo "[✓] ${FINAL}"
