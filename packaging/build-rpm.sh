#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
cmake -P cmake/dependencies.cmake
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
version=$(sed -nE 's/^project\(rpmbridge VERSION ([0-9.]+) .*/\1/p' CMakeLists.txt)
test -n "$version"
base=rpmbridge-$version
mkdir -p "$work/SOURCES" dist
tar czf "$work/SOURCES/$base.tar.gz" --transform="s,^,$base/," \
    CMakeLists.txt LICENSE src profiles cmake/*.cmake packaging/rpmbridge.conf packaging/rpmbridge.sysusers \
    .deps/*.tar.gz examples/*.toml README.md docs/*.md tests/*.cpp tests/*.h tests/fixtures tests/native.sh tests/signed-fixtures.sh tests/https.mjs
sed "s/@PROJECT_VERSION@/$version/" packaging/rpmbridge.spec > "$work/rpmbridge.spec"
rpmbuild --define "_topdir $work" -ba "$work/rpmbridge.spec"
cp "$work"/RPMS/*/"$base"-*.rpm "$work"/SRPMS/*.rpm dist/
(cd dist && sha256sum "$base"-*.rpm > SHA256SUMS)
