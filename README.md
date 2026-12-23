# rpmbridge

**Experimental** — Review generated sources before enabling them.

rpmbridge is a DNF5 plugin for installing and updating RPMs from projects that publish packages without a repository. It supports GitHub Releases, GitLab, Forgejo, direct HTTPS links, JSON APIs, and web pages.

The plugin reads RPM headers using HTTP range requests and caches repository metadata locally. DNF resolves dependencies, downloads full packages directly from the source, and verifies them before installation.

## Install on Fedora 44 and 45

Download the [latest release](https://github.com/mag7ster/rpmbridge/releases/latest) for x86_64 or aarch64. The RPMs are unsigned. Compare the SHA-256 with the digest on GitHub before installing.

```sh
gh release download --repo mag7ster/rpmbridge --pattern "*.$(uname -m).rpm" --output rpmbridge.rpm
sha256sum rpmbridge.rpm
sudo dnf install ./rpmbridge.rpm
```

See [local build instructions](docs/build.md) to build from source.

## Check rpmbridge’s own releases

```sh
dnf rpmbridge add https://github.com/mag7ster/rpmbridge --asset 'rpmbridge-*.${basearch}.rpm' --dry-run --allow-unsigned
sudo dnf rpmbridge add https://github.com/mag7ster/rpmbridge --asset 'rpmbridge-*.${basearch}.rpm' --allow-unsigned
sudo dnf rpmbridge check rpmbridge
```

This tracks releases for your architecture. Signature checks block automatic upgrades from unsigned RPMs. Repeat the manual installation above in a fresh directory to upgrade.

For a signed source, use the package name printed by `add`. Keep other repositories enabled so DNF can resolve dependencies.

```sh
sudo dnf install rpmbridge
sudo dnf upgrade rpmbridge
```

Release sources expose up to three matching releases by default for [downgrades and reinstalls](docs/commands.md#working-with-versions).

See the [command reference](docs/commands.md) for filters, diagnostics and repairs. For other providers, write a [source configuration](docs/configuration.md) in `/etc/rpmbridge/sources.d/`.

## Security

Only add sources you trust. By default, rpmbridge requires a SHA-256 checksum and HTTP range support. For signed RPMs without a published digest, see [manual approval](docs/configuration.md#manual-checksum-approval). DNF checks RPM signatures, so an unsigned package can appear in search results and still fail to install.

For trusted release sources, [`--allow-unsigned`](docs/configuration.md#checksums-and-trust) disables RPM signature checks for that source and its future updates. SHA-256 remains mandatory.

## License

rpmbridge is licensed under the [GNU GPL version 3 or later](LICENSE).
