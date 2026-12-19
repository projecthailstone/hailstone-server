#!/usr/bin/env bash
# Installs the Node.js the GUI build needs into the build image (owner's answer 37: Node in the build image, the
# GUI built offline from vendor/). Run once by the image's Dockerfile, as root:
#
#   COPY hs-control/web/tools/install-node.sh /tmp/
#   RUN /tmp/install-node.sh && rm /tmp/install-node.sh
#
# The version is pinned and the tarball checked against its SHA-256 (from nodejs.org's SHASUMS256.txt). With
# NODE_TARBALL=<file> it installs that file (checked the same way) instead of downloading; PREFIX (default /usr/local)
# says where.
set -euo pipefail
version=v26.15.0
case "$(uname -m)" in
	x86_64) arch=x64; sum=8cca2e7a67e8e7d21ba7929638b18c5ad1c77a3229c1105b687dd1522b7c3fc6 ;;
	aarch64) arch=arm64; sum=9e5b85bcf94d014fa1790a3215f9d72974ad5832fa9f9b9459fa01d415fd30af ;;
	*) echo "install-node.sh: no Node.js pinned for $(uname -m)" >&2; exit 1 ;;
esac
prefix=${PREFIX:-/usr/local}
name=node-$version-linux-$arch.tar.xz
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
if [ -n "${NODE_TARBALL:-}" ]; then
	cp "$NODE_TARBALL" "$tmp/$name"
else
	curl -fsSL "https://nodejs.org/dist/$version/$name" -o "$tmp/$name"
fi
echo "$sum  $tmp/$name" | sha256sum -c --quiet -
mkdir -p "$prefix"
tar -xJf "$tmp/$name" -C "$prefix" --strip-components=1 --no-same-owner \
	"node-$version-linux-$arch/bin" "node-$version-linux-$arch/lib" "node-$version-linux-$arch/include"
"$prefix/bin/node" --version
PATH="$prefix/bin:$PATH" "$prefix/bin/npm" --version
