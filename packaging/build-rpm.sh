#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
cmake -P cmake/dependencies.cmake
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
base=rpmbridge-0.2.0
mkdir -p "$work/SOURCES" dist
tar czf "$work/SOURCES/$base.tar.gz" --transform="s,^,$base/," \
    CMakeLists.txt LICENSE src profiles cmake/*.cmake packaging/rpmbridge.conf packaging/rpmbridge.sysusers \
    .deps/*.tar.gz examples/*.toml README.md docs/*.md tests/*.cpp tests/*.h tests/fixtures tests/native.sh tests/https.mjs
rpmbuild --define "_topdir $work" -ba packaging/rpmbridge.spec
cp "$work"/RPMS/*/"$base"-*.rpm "$work"/SRPMS/*.rpm dist/
(cd dist && sha256sum "$base"-*.rpm > SHA256SUMS)
