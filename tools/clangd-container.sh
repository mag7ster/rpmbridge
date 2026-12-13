#!/bin/bash
# Export the compile database and headers from a configured Fedora build container.
set -euo pipefail
cd "$(dirname "$0")/.."
container=${1:?Usage: clangd-container.sh CONTAINER [SOURCE_DIR]}
src=${2:-/native}
mkdir -p build/clangd
podman exec -w "$src" "$container" cmake -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >/dev/null
podman exec -w "$src" "$container" bash -ec '
tar cf - build/vendor/lexbor-*/source build/vendor/jsoncons-*/include build/compile_commands.json \
  -C / usr/include/{gtest,dnf5,libdnf5-cli,libdnf5,librepo,solv,toml++,curl,rpm,re2,createrepo_c,sqlite3.h,fmt,absl,libmount,blkid,modulemd-2.0,glib-2.0,sysprof-6,libxml2,openssl} usr/lib64/glib-2.0/include' |
    tar xf - -C build/clangd
jq --arg root "$PWD" --arg src "$src" '
  map(select(.file|endswith(".cpp")) |
    .directory=$root |
    .file=($root+(.file|ltrimstr($src))) |
    .command=(.command | split($src+"/build/vendor/") | join($root+"/build/clangd/build/vendor/")
       | split($src+"/src")|join($root+"/src")
       | split($src+"/tests/")|join($root+"/tests/")
       | split("-isystem /usr/")|join("-isystem "+$root+"/build/clangd/usr/")
       | sub(" -c "; " -isystem "+$root+"/build/clangd/usr/include -c ")) |
    del(.output))' build/clangd/build/compile_commands.json > build/clangd/commands.json
mv build/clangd/commands.json build/compile_commands.json
