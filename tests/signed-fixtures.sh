#!/bin/bash
# Build two test-only packages and export their public key for a disposable Fedora container.
set -euo pipefail
test -f /run/.containerenv
out=${1:?Specify a new output directory}
mkdir "$out"
out=$(realpath "$out")
export GNUPGHOME
GNUPGHOME=$(mktemp -d)
trap 'rm -rf "$GNUPGHOME"' EXIT
gpg --batch --pinentry-mode loopback --passphrase '' --quick-generate-key \
    'rpmbridge test <test@example.invalid>' rsa3072 sign 1d
key=$(gpg --batch --with-colons --list-keys | awk -F: '$1=="fpr" { print $10; exit }')
gpg --batch --armor --export "$key" > "$out/key.asc"
for name in rpmbridge-fixture rpmbridge-other; do
    for version in 1 2; do
        cat > "$GNUPGHOME/test.spec" <<SPEC
Name: $name
Version: $version
Release: 1
Summary: Disposable transaction fixture
License: MIT
BuildArch: noarch
%description
Test data only.
%install
mkdir -p %{buildroot}/usr/share/$name
echo $version > %{buildroot}/usr/share/$name/version
%files
/usr/share/$name
SPEC
        rpmbuild -bb --define "_topdir $GNUPGHOME" "$GNUPGHOME/test.spec"
        cp "$GNUPGHOME/RPMS/noarch/$name-$version-1.noarch.rpm" "$out/$name-$version.rpm"
        rpmsign --define "_openpgp_sign_id $key" --addsign "$out/$name-$version.rpm"
    done
done
