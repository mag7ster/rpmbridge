#!/bin/bash
# Run only in a disposable Fedora 45 container with the local RPM installed.
set -euo pipefail
test -f /run/.containerenv
cd "$(dirname "$0")/.."
dir=/etc/rpmbridge/sources.d
test ! -e "$dir/test.toml"
install -m644 examples/old.toml "$dir/test.toml"
install -m644 examples/github.toml "$dir/github.toml"
dnf -q --repo=rpmbridge-github search bitwarden | grep -i bitwarden
dnf -q --repo=rpmbridge-github repoquery --list bitwarden | grep -Fx /opt/Bitwarden/bitwarden
dnf -q -C --repo=rpmbridge-github repoquery bitwarden | grep bitwarden
dnf -q --repo=rpmbridge-test --repo=rpmbridge-github repoquery adns bitwarden
pointer=(/var/cache/rpmbridge/work/rpmbridge-test/*.current)
before=$(stat -c %i "${pointer[0]}")
dnf -q --refresh --repo=rpmbridge-test repoquery adns
test "$before" != "$(stat -c %i "${pointer[0]}")"
dnf -y --repo=rpmbridge-test install adns
rpm -q adns-1.6.1-7.fc45
install -m644 examples/new.toml "$dir/test.toml"
test ! -e "$dir/unavailable.toml"
sed 's|{origin}|https://127.0.0.1:1|' tests/fixtures/config/https.toml > "$dir/unavailable.toml"
dnf -y --repo=rpmbridge-test --repo=rpmbridge-unavailable upgrade adns 2>/tmp/rpmbridge-outage.log
grep -F 'Skipping unavailable repository rpmbridge-unavailable' /tmp/rpmbridge-outage.log
dnf -y rpmbridge remove unavailable
rpm -q adns-1.6.2-2.fc45
printf '\n[trust]\nallow_unsigned=true\n' >> "$dir/github.toml"
if dnf --setopt=rpmbridge-github.mirrorlist=https://example.invalid/list --repo=rpmbridge-github repoquery > /tmp/unsafe.log 2>&1; then exit 1; fi
grep -F allow_unsigned /tmp/unsafe.log
dnf -q -C --repo=rpmbridge-test repoquery adns | grep '1.6.2'
install -m644 examples/github.toml "$dir/github.toml"
