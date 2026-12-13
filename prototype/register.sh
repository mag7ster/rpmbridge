#!/bin/sh
set -eu
cd "$(dirname "$0")"
file=${1:?Usage: ./register.sh name.toml}
name=${file%.toml}
case "$name" in ''|*[!a-zA-Z0-9_-]*) echo 'Use a local name.toml' >&2; exit 1;; esac
test "$file" = "$name.toml" && test -f "./$file" || exit 1
id=external-$name
dest=/etc/yum.repos.d/$id.repo
test ! -e "/etc/dnf/external-rpm.d/$file" || { echo "Config already exists" >&2; exit 1; }
if test -e "$dest"; then
    echo "$dest already exists, edit /etc/dnf/external-rpm.d/$file directly" >&2
    exit 1
fi
install -D -m644 "./$file" "/etc/dnf/external-rpm.d/$file"
sed "s/^\\[external\\]$/[$id]/;s/^name=.*/name=$id/" external.repo > "$dest"
