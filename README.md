# rpmbridge

rpmbridge is a DNF5 plugin for installing and updating RPMs from projects that publish packages without a repository. It supports GitHub Releases, GitLab, Forgejo, direct HTTPS links, JSON APIs, and web pages.

The plugin reads RPM headers using HTTP range requests and caches repository metadata locally. DNF resolves dependencies, downloads full packages directly from the source, and verifies them before installation.

## Build and install

Tested on Fedora 45 (x86_64). From the repository root, run

```sh
sudo dnf install gcc-c++ cmake ninja-build pkgconf-pkg-config rpm-build \
    libdnf5-devel rpm-devel createrepo_c-devel libcurl-devel \
    openssl-devel re2-devel tomlplusplus-devel

./packaging/build-rpm.sh
sudo dnf install ./dist/dnf5-external-rpm-*.x86_64.rpm
```

The build script downloads pinned versions of Lexbor and jsoncons, verifies their SHA-256 checksums, and runs the test suite.

## Add a source

Create `/etc/dnf/external-rpm.d/myapp.toml`. Replace `owner/project` and the asset pattern with the upstream repository and RPM filename pattern.

```toml
[source]
provider = "github"
repository = "owner/project"
asset = "myapp-*.x86_64.rpm"
```

See the [configuration reference](docs/configuration.md) for all providers and checksum options.

The filename determines the DNF repository ID. Use `--repo` to see which packages the source provides. Leave other repositories enabled during installation so DNF can find dependencies.

```sh
dnf --repo=external-myapp repoquery
sudo dnf install myapp
sudo dnf upgrade myapp
```

Use `dnf --refresh check-upgrade` to check for new releases before the one-hour cache expires. Remove the TOML file to stop tracking a source.

## Security

Only add sources you trust. By default, rpmbridge requires a SHA-256 checksum and HTTP range support. DNF checks RPM signatures, so an unsigned package can appear in search results and still fail to install.
