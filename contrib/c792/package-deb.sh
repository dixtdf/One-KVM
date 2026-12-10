#!/bin/sh
set -eu
export LC_ALL=C
umask 022

source_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
version=${1:?Usage: package-deb.sh VERSION [OUTPUT_DIRECTORY]}
output_dir=${2:-out}
package=one-kvm-c792-bridge
dpkg --validate-version "$version"
if [ "$(dpkg --print-architecture)" != arm64 ]; then
    printf 'Build this package in an ARM64 Debian environment\n' >&2
    exit 1
fi

mkdir -p "$output_dir"
output_dir=$(CDPATH= cd -- "$output_dir" && pwd)
staging=$(mktemp -d)
trap 'rm -rf "$staging"' EXIT
chmod 755 "$staging"

install -d "$staging/DEBIAN" "$staging/usr/lib/$package"
cc -std=c11 -O2 -Wall -Wextra -Werror "$source_dir/c792-nv12-bridge.c" \
    -o "$staging/usr/lib/$package/bridge" -lyuv
install -m 755 "$source_dir/start" "$staging/usr/lib/$package/start"
install -D -m 644 "$source_dir/1080p50.hex" "$staging/usr/share/$package/1080p50.hex"
install -D -m 644 "$source_dir/one-kvm-c792-continuity.service" \
    "$staging/usr/lib/systemd/system/one-kvm-c792-continuity.service"
install -D -m 644 "$source_dir/README.md" "$staging/usr/share/doc/$package/README.md"
install -D -m 644 "$source_dir/../../LICENSE" "$staging/usr/share/doc/$package/copyright"

# Query the built ELF so dependencies track the Debian build environment.
mkdir "$staging/debian"
: > "$staging/debian/control"
dependencies=$(cd "$staging" && dpkg-shlibdeps -O -e"usr/lib/$package/bridge")
rm -r "$staging/debian"
cat > "$staging/DEBIAN/control" <<EOF
Package: $package
Version: $version
Architecture: arm64
Section: video
Priority: optional
Maintainer: One-KVM custom build <106577535+dixtdf@users.noreply.github.com>
Homepage: https://github.com/dixtdf/One-KVM
Depends: ${dependencies#shlibs:Depends=}, kmod, v4l-utils
Recommends: v4l2loopback-dkms
Description: Continuous C792 HDMI video input for One-KVM
 Provides fixed 1080p30 NV12 through a V4L2 loopback, with a placeholder
 while the HDMI source is disconnected or changes mode.
 The systemd service is enabled separately on compatible Raspberry Pi hosts.
EOF

dpkg-deb --root-owner-group --build "$staging" "${output_dir}/${package}_${version}_arm64.deb"
