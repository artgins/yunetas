#!/bin/bash

source ./repos2clone.sh

if ! command -v ldconfig >/dev/null 2>&1; then
    echo "ldconfig is not available in PATH. Exiting. Add /usr/sbin/ to PATH"
    exit 1
fi

if ! command -v ninja >/dev/null 2>&1; then
    echo "ninja is not available in PATH. Exiting. Install it: 'sudo apt install ninja-build' (Debian/Ubuntu) or 'sudo dnf install ninja-build' (RHEL/Rocky)"
    exit 1
fi

#----------------------------------------#
#       Disable the Merde for backends
#----------------------------------------#
# WARNING only in backend hosts, to delete sleep of machine:
#sudo systemctl mask sleep.target suspend.target hibernate.target hybrid-sleep.target

# To restore
#sudo systemctl unmask sleep.target suspend.target hibernate.target hybrid-sleep.target

#  A clone never waits for a username: GitHub answers 401 to anonymous
#  clones of public repos when it is loaded (several nodes cloning at once),
#  and git then asks on the terminal, which hangs an unattended run.
#  Fail instead, with the error.
export GIT_TERMINAL_PROMPT=0

#  Exit immediately if a command exits with a non-zero status.
set -e

#----------------------------------------#
#       Remove build
#----------------------------------------#
rm -rf build/
mkdir build
cd build


echo ""
echo "=======================CLONING====================="

# Loop through the list of repositories and clone each one
for REPO_URL in "${!REPOS[@]}"; do
    VERSION="${REPOS[$REPO_URL]}"

    # Extract the repository name from the URL
    REPO_NAME=$(basename -s .git "$REPO_URL")

    # Clone the repository with the specified version
    echo ""
    echo "===================> Cloning $REPO_NAME from $REPO_URL"
    git_with_retry clone "$REPO_URL"

    # The tag must be the commit repos2clone.sh pins: stop here, before
    # anything is configured, when it is not.
    if ! (cd "$REPO_NAME" && checkout_pinned "$REPO_NAME" "$VERSION" "${COMMITS[$REPO_URL]}"); then
        exit 1  # Error already printed
    fi

    # Optional: Print a message after each repository is cloned
    echo "<=================== Finished cloning $REPO_NAME"
    echo ""
done

# Optional: Print a final message
echo "All repositories have been cloned, each at its pinned commit."

#----------------------------------------#
#       openresty: release tarball
#----------------------------------------#
#  The tarball is kept in sources/, in the repository: openresty.org was
#  down for a day (HTTP 502, 2026-12-05) and the round stopped here after
#  every clone was done. It is checked against SHA256_OPENRESTY whatever it
#  comes from. Only when sources/ has no tarball of this tag (TAG_OPENRESTY
#  was bumped and the new one is not saved yet) is it downloaded, into
#  sources/, to be committed with the bump.
echo ""
OPENRESTY_TARBALL="openresty-$TAG_OPENRESTY.tar.gz"
OPENRESTY_SOURCE="../sources/$OPENRESTY_TARBALL"
if [ -f "$OPENRESTY_SOURCE" ]; then
    echo "===================> openresty-$TAG_OPENRESTY from sources/$OPENRESTY_TARBALL"
else
    echo "===================> Downloading openresty-$TAG_OPENRESTY into sources/"
    if ! curl -fsSL -o "$OPENRESTY_SOURCE.part" \
            "https://openresty.org/download/$OPENRESTY_TARBALL"; then
        rm -f "$OPENRESTY_SOURCE.part"
        echo "ERROR: cannot download $OPENRESTY_TARBALL and sources/ has no copy of it"
        exit 1
    fi
    mv "$OPENRESTY_SOURCE.part" "$OPENRESTY_SOURCE"
    echo "NOTE: sources/$OPENRESTY_TARBALL is new: commit it with the bump of TAG_OPENRESTY"
fi
if ! echo "$SHA256_OPENRESTY  $OPENRESTY_SOURCE" | sha256sum -c -; then
    echo "ERROR: sources/$OPENRESTY_TARBALL is not the tarball SHA256_OPENRESTY pins"
    exit 1
fi
mkdir -p openresty
tar -xzf "$OPENRESTY_SOURCE" -C openresty
echo "<=================== Finished openresty-$TAG_OPENRESTY"

cd ..
