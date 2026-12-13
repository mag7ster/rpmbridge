#!/bin/bash
# Run only in a disposable Fedora 45 container with the local RPM installed.
set -euo pipefail
test -f /run/.containerenv
cd "$(dirname "$0")/.."
dir=/etc/dnf/external-rpm.d
test ! -e "$dir/test.toml"
install -m644 examples/old.toml "$dir/test.toml"
install -m644 examples/github.toml "$dir/github.toml"
dnf -q --repo=external-github search bitwarden | grep -i bitwarden
dnf -q --repo=external-github repoquery --list bitwarden | grep -Fx /opt/Bitwarden/bitwarden
dnf -q -C --repo=external-github repoquery bitwarden | grep bitwarden
dnf -q --repo=external-test --repo=external-github repoquery adns bitwarden
pointer=(/var/cache/libdnf5/external-rpm/external-test/*.current)
before=$(stat -c %i "${pointer[0]}")
dnf -q --refresh --repo=external-test repoquery adns
test "$before" != "$(stat -c %i "${pointer[0]}")"
dnf -y --repo=external-test install adns
rpm -q adns-1.6.1-7.fc45
install -m644 examples/new.toml "$dir/test.toml"
dnf -y --repo=external-test upgrade adns
rpm -q adns-1.6.2-2.fc45
printf '\n[trust]\nallow_unsigned=true\n' >> "$dir/github.toml"
if dnf --repo=external-github repoquery > /tmp/unsafe.log 2>&1; then exit 1; fi
grep -F allow_unsigned /tmp/unsafe.log
dnf -q -C --repo=external-test repoquery adns | grep '1.6.2'
install -m644 examples/github.toml "$dir/github.toml"
