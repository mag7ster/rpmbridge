#!/bin/sh
# Only run in a disposable Fedora 45 container.
set -eu
test -f /run/.containerenv
cd /opt/dnf5-external-rpm
install -Dm644 external.actions /etc/dnf/libdnf5-plugins/actions.d/external.actions
./register.sh github.toml
./register.sh old.toml
dnf -q --repo=external-github search bitwarden | grep -i bitwarden
dnf -q --repo=external-github repoquery --list bitwarden | grep /opt/Bitwarden/bitwarden
dnf -q --repo=external-old --repo=external-github repoquery adns bitwarden
dnf -q -C --repo=external-github repoquery bitwarden | grep bitwarden
dnf -y --repo=external-old install adns
rpm -q adns-1.6.1-7.fc45
install -m644 new.toml /etc/dnf/external-rpm.d/old.toml
dnf -y --repo=external-old upgrade adns
rpm -q adns-1.6.2-2.fc45
