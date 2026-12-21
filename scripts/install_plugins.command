#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Optional, user-local install. Never replace an existing plug-in.
set -euo pipefail
cd "$(dirname "$0")"
printf '%s\n' 'Quit your DAW before installing. Choose a format for this Mac account.' \
    '1  Audio Unit (Logic Pro)' '2  VST3 (Live, FL Studio and other hosts)' \
    '3  Both' 'Return to cancel'
read -r choice || exit 0
case "$choice" in
    1|2|3) ;;
    *) echo "Cancelled."; exit 0 ;;
esac
base="${HOME:?}/Library/Audio/Plug-Ins"
install_bundle() (
    local name="$1" folder="$base/$2"
    local dest="$folder/$name"
    if [[ -e "$dest" || -L "$dest" ]]; then
        echo "Skipped existing $dest. To update, move it outside the scan folder first."
        return 0
    fi
    /usr/bin/codesign --verify --strict --deep "$name"
    /bin/mkdir -p "$folder"
    local stage
    stage=$(/usr/bin/mktemp -d "$folder/.choralim.XXXXXXXX")
    trap '/bin/rm -rf "$stage"' EXIT
    /usr/bin/ditto "$name" "$stage/$name"
    /usr/bin/codesign --verify --strict --deep "$stage/$name"
    /bin/mv -n "$stage/$name" "$folder/"
    [[ ! -e "$stage/$name" ]] || { echo "Destination already exists."; exit 1; }
    echo "Installed $dest"
)
if [[ "$choice" != 2 ]]; then install_bundle Choralim.component Components; fi
if [[ "$choice" != 1 ]]; then install_bundle Choralim.vst3 VST3; fi
echo "Reopen your DAW and rescan. See INSTALL.txt for recording permissions and track companion setup."
