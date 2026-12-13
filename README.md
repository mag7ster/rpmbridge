# rpmbridge

**Experimental** — Tested on Fedora 45 (x86_64). Review generated sources before enabling them.

rpmbridge is a DNF5 plugin for installing and updating RPMs from projects that publish packages without a repository. It supports GitHub Releases, GitLab, Forgejo, direct HTTPS links, JSON APIs, and web pages.

The plugin reads RPM headers using HTTP range requests and caches repository metadata locally. DNF resolves dependencies, downloads full packages directly from the source, and verifies them before installation.

## Build and install

Use a C++23 compiler and standard library. From the repository root, run

```sh
sudo dnf install gcc-c++ cmake ninja-build pkgconf-pkg-config rpm-build \
    dnf5-devel libdnf5-cli-devel libdnf5-devel rpm-devel createrepo_c-devel libcurl-devel \
    libxml2-devel zlib-devel glib2-devel openssl-devel re2-devel tomlplusplus-devel gtest-devel

./packaging/build-rpm.sh
sudo dnf install ./dist/rpmbridge-*.x86_64.rpm
```

The build script downloads pinned versions of Lexbor and jsoncons, verifies their SHA-256 checksums, and runs the test suite.

## Add a source

Preview the generated configuration, then repeat with `sudo` and omit `--dry-run` to save it.

```sh
dnf rpmbridge add https://github.com/owner/project --dry-run
sudo dnf rpmbridge add https://github.com/owner/project
dnf rpmbridge list
```

Use the package name printed by `add` for installation and upgrades. Keep other repositories enabled so DNF can resolve dependencies.

```sh
sudo dnf install myapp
sudo dnf upgrade myapp
```

See the [command reference](docs/commands.md) for filters, diagnostics and repairs. For other providers, write a [source configuration](docs/configuration.md) in `/etc/rpmbridge/sources.d/`.

## Security

Only add sources you trust. By default, rpmbridge requires a SHA-256 checksum and HTTP range support. DNF checks RPM signatures, so an unsigned package can appear in search results and still fail to install.

For trusted release sources, [`--allow-unsigned`](docs/configuration.md#checksums-and-trust) disables RPM signature checks for that source and its future updates. SHA-256 remains mandatory.

## License

rpmbridge is licensed under the [GNU GPL version 3 or later](LICENSE).
