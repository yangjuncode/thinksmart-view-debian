#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Render the shared speaker variant without editing the direct playback template.
set -eu
cd "$(dirname "$0")"
sed -e '/^# Note: dmix/d' -e 's/pcm "hw:0,0"/pcm "ts_shared"/' rootfs/etc/asound.conf
cat shared-playback.conf
