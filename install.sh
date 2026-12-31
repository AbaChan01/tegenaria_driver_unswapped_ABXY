#!/bin/bash
# Builds and installs the driver through DKMS, plus the udev rule. Run with sudo.
set -euo pipefail
trap 'echo "FAILED at line $LINENO: $BASH_COMMAND" >&2' ERR
[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
cd "$(dirname "$(readlink -f "$0")")"
kernelver=$(uname -r)  # dkms.conf refers to it
. ./dkms.conf
name=$PACKAGE_NAME ver=$PACKAGE_VERSION

if [ -d "/var/lib/dkms/$name/$ver" ]; then
  dkms remove "$name/$ver" --all
fi

# A real copy, so that DKMS keeps working if this folder is moved or deleted
rm -rf "/usr/src/$name-$ver"
install -d "/usr/src/$name-$ver"
install -m 644 hid-gamesir-t3lite.c Makefile dkms.conf "/usr/src/$name-$ver/"
dkms install "$name/$ver"

install -m 644 72-gamesir-t3lite.rules /etc/udev/rules.d/
udevadm control --reload

if [ -d /sys/module/hid_gamesir_t3lite ]; then rmmod hid_gamesir_t3lite; fi
modprobe hid-gamesir-t3lite
echo "OK: now unplug the gamepad and plug it back in"
