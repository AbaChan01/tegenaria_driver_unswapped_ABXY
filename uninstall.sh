#!/bin/bash
# Removes everything install.sh has installed. Run with sudo.
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR
[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
cd "$(dirname "$(readlink -f "$0")")"
kernelver=$(uname -r)  # dkms.conf refers to it
. ./dkms.conf
name=$PACKAGE_NAME ver=$PACKAGE_VERSION

rm -f /etc/udev/rules.d/72-gamesir-t3lite.rules
udevadm control --reload
if [ -d /sys/module/hid_gamesir_t3lite ]; then rmmod hid_gamesir_t3lite; fi
if [ -d "/var/lib/dkms/$name/$ver" ]; then dkms remove "$name/$ver" --all; fi
rm -rf "/usr/src/$name-$ver"
echo "OK: replug the gamepad, it will work through xpad again"
