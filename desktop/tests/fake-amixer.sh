#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Test double for the fixed amixer invocation used by thinksmart-screen. It is confined to the private current
# working directory created by volume-key-test and refuses to run outside that dedicated test environment.
set -eu

if [ "${THINKSMART_VOLUME_KEY_TEST-}" != "relative-paths-v1" ]; then
    echo "fake-amixer.sh only runs inside volume-key-test" >&2
    exit 64
fi

state=fake-amixer-raw
fail_path=fake-amixer-fail
fail_cset_path=fake-amixer-fail-cset
[ -f "$state" ] || echo 61 > "$state"
raw=$(cat "$state")

print_control() {
    cat <<OUT
numid=50,iface=MIXER,name='Speaker Amp Master Playback Volume'
  ; type=INTEGER,access=rw---R--,values=2,min=0,max=85,step=0
  : values=$raw,$raw
  | dBscale-min=-85.00dB,step=1.00dB,mute=1
OUT
}

if [ "$#" -lt 4 ] || [ "$1" != "-c" ] || [ "$2" != "cd18781y" ] ||
    [ "$4" != "name=Speaker Amp Master Playback Volume" ]; then
    echo bad-argv >&2
    exit 2
fi
if [ -e "$fail_path" ] || { [ "$3" = "cset" ] && [ -e "$fail_cset_path" ]; }; then
    echo forced-failure >&2
    exit 1
fi
case $3 in
    cget)
        print_control
        ;;
    cset)
        if [ "$#" -lt 5 ]; then
            echo missing-value >&2
            exit 2
        fi
        value=${5%%,*}
        case $value in ''|*[!0-9]*)
            echo bad-value >&2
            exit 2
            ;;
        esac
        if [ "$value" -gt 85 ]; then
            echo out-of-range >&2
            exit 2
        fi
        echo "$value" > "$state"
        raw=$value
        print_control
        ;;
    *)
        echo bad-command >&2
        exit 2
        ;;
esac
