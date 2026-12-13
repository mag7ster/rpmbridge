# Source configuration v1

Place one TOML file per source in `/etc/dnf/external-rpm.d/`. A file named `example.toml` creates the DNF repository `external-example`. Use ASCII letters, digits, hyphens and underscores in filenames. Use public HTTPS endpoints and keep credentials out of configuration files.

```toml
version = 1

[source]
provider = "github"
repository = "owner/project"
tag = "v*"
asset = "*.x86_64.rpm"
```

Omitting `version` selects v1. Unknown fields and versions are rejected. Check a file without network access with `/usr/libexec/dnf5-external-rpm/prepare --check example.toml`. A successful check does not guarantee that the server returns matching assets.

## Discovery

| source.provider | Required fields | Optional fields |
| --- | --- | --- |
| github | repository | tag, asset |
| gitlab | repository | host, tag, asset |
| forgejo | host, repository | tag, asset |
| direct | url | |
| json | url, items, link | digest, size_path, template |
| html | url, selector | attribute, asset, template |
| regex | url, regex | asset, template |

Release providers select the first matching release in API order, searching at most ten pages. They skip releases marked as drafts or prereleases. The default globs are `*` for tags and `*.rpm` for assets. Use `owner/project` for repository names. GitLab also accepts subgroups and defaults to `https://gitlab.com`. Set host to the HTTPS instance URL without a trailing slash.

JSON sources use jsoncons JSONPath. `items` selects records. Each of the remaining paths must match one value per record. Size is in bytes. Digests are SHA-256 hex strings, optionally prefixed with `sha256:`.

```toml
[source]
provider = "json"
url = "https://example.org/releases.json"
items = "$.artifacts[*]"
link = "$.download"
size_path = "$.bytes"
digest = "$.sha256"
```

HTML sources extract the selected attribute (default `href`) from CSS matches. Regex sources extract the first capture group using RE2. With any of these three providers, `template` substitutes `{url}` before resolving links relative to the source URL.

```toml
[source]
provider = "html"
url = "https://example.org/downloads/"
selector = "a.download"
asset = "*.x86_64.rpm"

[checksum]
provider = "file"
checksum_url = "SHA256SUMS"
```

## Checksums and trust

Choose one independent `[checksum]` provider.

| provider | SHA-256 source |
| --- | --- |
| api (default) | Release asset digest or JSON digest field |
| config | Explicit `sha256` of 64 lowercase hexadecimal characters |
| file | `checksum_url` relative to the RPM or absolute. Supports `{url}` and `{name}`. A custom RE2 `regex` must capture exactly one digest in group one. |
| header | HTTP header named by `header`, defaulting to `Content-Digest` |

Optional `length` overrides the size in bytes. Otherwise the worker uses the source size, HEAD or a one-byte range probe. ETags only revalidate cached discovery and checksum documents.

By default, preparation requires a digest, a size and working byte ranges. Setting `allow_full_download = true` in `[metadata]` permits a full preliminary download when these are unavailable. DNF still downloads the package during its own transaction.

Signature checks are enabled by default. The only supported TOML exception is `allow_unsigned = true` in `[trust]` for a single direct URL with an independently verified digest pinned via `checksum.provider = "config"`. Update both the URL and pin for each new version.
