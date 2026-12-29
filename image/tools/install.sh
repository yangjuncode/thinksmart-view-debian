#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
# Debian on a Lenovo ThinkSmart View in one command: fetches install.py (next to this file in the repository) and
# runs it with the arguments given here. Everything it does and asks is install.py's (docs/flashing.md).
#
#   curl -fsSL https://raw.githubusercontent.com/m0s4ik/thinksmart-view-debian/main/image/tools/install.sh | sh
#   ... | sh -s -- --app home-companion          arguments go after "sh -s --"
#
# The answers are read from the terminal, not from the pipe this script comes through.
set -eu

REF=${THINKSMART_REF:-main}        # the branch or tag install.py is taken from
TOOLS=https://raw.githubusercontent.com/m0s4ik/thinksmart-view-debian/$REF/image/tools
URL=${THINKSMART_INSTALL_URL:-$TOOLS/install.py}

PY=                                 # edl needs 3.10, and what is called python3 can be older (on macOS it is 3.9)
for p in python3 python3.15 python3.14 python3.13 python3.12 python3.11 python3.10 python; do
    if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import sys; sys.exit(sys.version_info < (3, 10))' 2>/dev/null; then
        PY=$p
        break
    fi
done
if [ -z "$PY" ]; then
    echo "Python 3.10 or newer is needed and was not found."
    echo "  macOS: brew install python   (or https://www.python.org/downloads/)"
    echo "  Debian 12, Ubuntu 22.04 or newer: sudo apt install python3 python3-venv"
    exit 1
fi
command -v curl >/dev/null 2>&1 || { echo "curl is needed and was not found."; exit 1; }

# a folder of its own: next to the script Python also looks for its modules, and /tmp is everybody's
dir=$(mktemp -d "${TMPDIR:-/tmp}/thinksmart-install.XXXXXX")
trap 'rm -rf "$dir"' EXIT
trap 'exit 130' INT TERM
if ! curl -fsSL "$URL" -o "$dir/install.py"; then
    echo "Could not download the installer from $URL: check the connection and run this again."
    exit 1
fi
# how install.py is run again, for the lines it tells the person to use
export THINKSMART_COMMAND="curl -fsSL $TOOLS/install.sh | sh -s --"
if (exec </dev/tty) 2>/dev/null; then
    "$PY" "$dir/install.py" "$@" </dev/tty
else
    "$PY" "$dir/install.py" "$@"
fi
