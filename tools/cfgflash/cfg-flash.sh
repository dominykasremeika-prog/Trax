#!/usr/bin/env bash
# CFG-FLASH launcher for Linux.
#
# On a machine that has never run CFG-FLASH this finds a suitable Python,
# builds a private virtualenv under .cfgflash/venv and installs the
# dependencies, then starts the tool. Afterwards it starts straight away.

set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

for candidate in python3.12 python3.11 python3.13 python3 python; do
    if command -v "$candidate" >/dev/null 2>&1; then
        exec "$candidate" "$HERE/cfgflash.py" "$@"
    fi
done

cat <<'EOF'

  CFG-FLASH could not find Python on this machine.

  Install Python 3.11 or newer, for example:

    Debian/Ubuntu   sudo apt install python3 python3-venv python3-pip
    Fedora          sudo dnf install python3 python3-pip
    Arch            sudo pacman -S python python-pip

EOF
exit 1
