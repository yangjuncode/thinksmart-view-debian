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
cset_echo_path=fake-amixer-cset-echo
log_path=fake-amixer-log
[ -f "$state" ] || echo 61 > "$state"

read_state() {
    raw=$(cat "$state")
    left=${raw%%,*}
    if [ "$raw" = "$left" ]; then
        right=$left
    else
        right=${raw#*,}
    fi
}

valid_channel() {
    case $1 in
        ''|*[!0-9]*)
            return 1
            ;;
    esac
    [ "$1" -le 85 ]
}

print_control() {
    read_state
    if [ "$1" = cset ] && [ -f "$cset_echo_path" ]; then
        echo_raw=$(cat "$cset_echo_path")
        left=${echo_raw%%,*}
        if [ "$echo_raw" = "$left" ]; then
            right=$left
        else
            right=${echo_raw#*,}
        fi
    fi
    cat <<OUT
numid=50,iface=MIXER,name='Speaker Amp Master Playback Volume'
  ; type=INTEGER,access=rw---R--,values=2,min=0,max=85,step=0
  : values=$left,$right
  | dBscale-min=-85.00dB,step=1.00dB,mute=1
OUT
}

if [ "$#" -lt 4 ] || [ "$1" != "-c" ] || [ "$2" != "cd18781y" ] ||
    [ "$4" != "name=Speaker Amp Master Playback Volume" ]; then
    echo bad-argv >&2
    exit 2
fi
echo "$3" >> "$log_path"
if [ -e "$fail_path" ] || { [ "$3" = "cset" ] && [ -e "$fail_cset_path" ]; }; then
    echo forced-failure >&2
    exit 1
fi
case $3 in
    cget)
        print_control cget
        ;;
    cset)
        if [ "$#" -lt 5 ]; then
            echo missing-value >&2
            exit 2
        fi
        pair=$5
        write_left=${pair%%,*}
        if [ "$pair" = "$write_left" ]; then
            write_right=$write_left
        else
            write_right=${pair#*,}
        fi
        if ! valid_channel "$write_left" || ! valid_channel "$write_right"; then
            echo bad-value >&2
            exit 2
        fi
        echo "$write_left,$write_right" > "$state"
        print_control cset
        ;;
    *)
        echo bad-command >&2
        exit 2
        ;;
esac
