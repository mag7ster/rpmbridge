# Local build on Fedora 45

Use a C++23 compiler and standard library. From the repository root, run

```sh
sudo dnf install gcc-c++ cmake ninja-build pkgconf-pkg-config rpm-build \
    dnf5-devel libdnf5-cli-devel libdnf5-devel rpm-devel createrepo_c-devel libcurl-devel \
    libxml2-devel zlib-devel glib2-devel openssl-devel re2-devel tomlplusplus-devel gtest-devel

./packaging/build-rpm.sh
sudo dnf install ./dist/rpmbridge-*.$(uname -m).rpm
```

The build script downloads pinned versions of Lexbor and jsoncons, verifies their SHA-256 checksums, and runs the test suite.

## GitHub Actions

Pull requests and pushes to main build on native x86_64 and aarch64 runners.
The Fedora 44 build containers run [Ansible](../packaging/ci.yml) and install
BuildRequires from the spec. The RPM check phase runs offline CTest.

To publish, push an annotated tag matching the CMake version (for example, `v0.2.3`) with release notes in its message.
The [workflow](../.github/workflows/rpm.yml) publishes both unsigned binary
RPMs together after both builds and smoke tests pass.
Release filenames omit the RPM release number. CI omits the distribution suffix and tests the same RPM in fresh Fedora 44
and 45 containers. Local builds keep the host distribution suffix. Source and debug RPMs stay out of releases.
