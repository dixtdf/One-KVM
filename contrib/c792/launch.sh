#!/bin/sh
set -eu

for entry in /sys/class/video4linux/video*; do
    [ -r "$entry/name" ] || continue
    [ "$(cat "$entry/name")" = unicam-image ] || continue
    exec /usr/local/libexec/c792-continuous-nv12 "/dev/${entry##*/}" /dev/video42
done

printf 'C792 unicam-image device is missing\n' >&2
exit 1
