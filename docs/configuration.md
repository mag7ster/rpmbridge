# Source configuration v1

Place one TOML file per source in `/etc/rpmbridge/sources.d/`. A file named `example.toml` creates the DNF repository `rpmbridge-example`. Use ASCII letters, digits, hyphens and underscores in filenames. Use public HTTPS endpoints and keep credentials out of configuration files.

```toml
version = 1

[source]
provider = "github"
repository = "owner/project"
tag = "v*"
asset = "*.x86_64.rpm"
```

Omitting `version` selects v1. Unknown fields and versions are rejected. Check a file without network access with `/usr/libexec/rpmbridge/prepare --check example.toml`. A successful check does not guarantee that the server returns matching assets.

## DNF variables

Use `${releasever}` and `${basearch}` in `source.asset`, `tag`, `url`, `template`, `repository`, `host` or `checksum.checksum_url`. For example, on Fedora 45 x86_64 the following pattern matches `app-1.0.fc45.x86_64.rpm`.

```toml
asset = "app-*.fc${releasever}.${basearch}.rpm"
```

For a single build shared across Fedora versions, use `asset = "app-*.${basearch}.rpm"`. Quote the pattern in the shell with single quotes, e.g. `--asset 'app-*.${basearch}.rpm'`. The add command saves the template. DNF supplies values on each run, including overrides such as `--releasever=44`. Templated sources use separate caches per release and architecture.

Only these two names are accepted. Environment variables are never read from the template. To check a template outside DNF, run `/usr/libexec/rpmbridge/prepare --check example.toml --target 45 x86_64`.

## Discovery

| source.provider | Required fields | Optional fields |
| --- | --- | --- |
| github, codeberg | repository | host, tag, asset, include_prereleases |
| gitlab | repository | host, tag, asset |
| forgejo, gitea | host, repository | tag, asset, include_prereleases |
| direct | url | |
| json | url, items, link | digest, size_path, template |
| html | url, selector | attribute, asset, template |
| regex | url, regex | asset, template |

Release providers select the first matching release in API order, searching at most ten pages. The default globs are `*` for tags and `*.rpm` for assets. Use `owner/project` for repository names. GitLab also accepts subgroups and defaults to `https://gitlab.com`. Set host to the HTTPS instance URL without a trailing slash.

Set `include_prereleases = true` under `[source]` to consider both stable releases and prereleases. Tag and asset filters still apply. By default, discovery and diagnostics skip releases marked as prereleases. Drafts are always skipped.

This option requires a profile with a `prerelease` field. The built-in GitLab profile has no such field. Use `tag` to select a release channel when the project distinguishes channels by tag. rpmbridge does not infer prerelease status from version strings.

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

When `checksum.provider` is omitted, release sources try the following in order on every refresh.

1. The release API's digest for the RPM.
2. An asset named after the RPM with `.sha256` or `.sha256sum` appended.
3. A shared manifest such as `SHA256SUMS`, `checksums.txt` or `project_1.2.3_checksums.txt` in the same release.

Discovery uses the download links returned by the release API. It does not probe guessed URLs. Multiple candidates at the same priority are an error. Use `--checksum-url` to select one explicitly. A malformed digest or an invalid manifest stops preparation.

An explicit `[checksum]` provider overrides discovery.

| provider | SHA-256 source |
| --- | --- |
| api | Release asset digest or JSON digest field |
| config | Explicit `sha256` of 64 lowercase hexadecimal characters |
| file | `checksum_url` relative to the RPM or absolute. Supports `{url}` and `{name}`. A custom RE2 `regex` must capture exactly one digest in group one. |
| header | HTTP header named by `header`, defaulting to `Content-Digest` |

For a shared manifest, use `--checksum-url SHA256SUMS`. The default parser accepts GNU-style lines (`<hash>  app.rpm` or `<hash> *app.rpm`) and BSD-style lines (`SHA256 (app.rpm) = <hash>`). A file with two matching lines is rejected. For per-package files containing that same line format, use `--checksum-url '{name}.sha256'`.

Per-package files ending in `.sha256` or `.sha256sum` may contain only the digest. For other file names you can specify the matching rule in TOML.

```toml
[checksum]
provider = "file"
checksum_url = "{name}.hash"
regex = '^([a-fA-F0-9]{64})\s*$'
```

The URL is resolved relative to the RPM download URL. If the manifest lives at another location, supply its absolute HTTPS URL. The only checksum URL placeholders are `{name}` and `{url}`.

The header provider reads the response to HEAD. Choose a header containing the digest of the complete RPM. For servers implementing [RFC 9530](https://www.rfc-editor.org/rfc/rfc9530.html), use `header = "Repr-Digest"` with a single SHA-256 value. A Content-Digest for an empty HEAD response does not represent the file.

Optional `length` overrides the size in bytes. Otherwise the worker uses the source size, HEAD or a one-byte range probe. ETags only revalidate cached discovery and checksum documents.

By default, preparation requires a digest, a size and working byte ranges. Setting `allow_full_download = true` in `[metadata]` permits a full preliminary download when these are unavailable. DNF still downloads the package during its own transaction.

RPM signature checks are enabled by default. To trust a release source that publishes unsigned RPMs, review its generated TOML before enabling it.

```sh
dnf rpmbridge add https://github.com/owner/project --allow-unsigned --dry-run
sudo dnf rpmbridge add https://github.com/owner/project --allow-unsigned
```

The second command asks for confirmation unless DNF already has a response such as `-y` or `--assumeno`. The flag saves this setting in the source file.

```toml
[trust]
allow_unsigned = true
```

This disables DNF package signature checks for **all packages and future updates** from that source, including signed packages. System RPM policy may still require signatures. Every RPM must have an external SHA-256 even with `allow_full_download = true`. A compromised publisher can replace both an RPM and its checksum. Remove the setting to restore signature checks.

The exception applies to release profiles and to direct URLs with an independently verified digest pinned via `checksum.provider = "config"`. Update both the direct URL and pin for each new version. Mirror lists and metalinks are incompatible with this setting.

## Source management

`dnf rpmbridge add URL` reads releases and RPM headers, prints a suggested TOML file and asks before saving. The package name determines the source ID, with punctuation other than hyphens replaced by underscores. Existing IDs are never overwritten. Use `--dry-run` for a preview. Review inferred globs because naming conventions vary. Override them with `--tag` and `--asset`. If the release API lacks SHA-256, use `--checksum-url SHA256SUMS` for a manifest published beside the RPM.

| Command after `dnf rpmbridge` | Action |
| --- | --- |
| `list` | Show source IDs and status |
| `info ID` | Display the path and TOML |
| `validate ID` | Check the TOML and profile offline |
| `check ID` | Refresh diagnostics and inspect RPM headers and signature presence |
| `repair ID [--dry-run]` | Preview a filter change and ask before saving |
| `disable ID` | Rename the file to `ID.toml.disabled` |
| `enable ID` | Validate and restore the file |
| `remove ID` | Confirm deletion of the file, leaving installed packages in place |

Use sudo for changes. Signature presence does not establish trust. DNF verifies packages during a transaction.

## Minimum release age

To wait three days before offering a release through DNF, add this setting to the source file. If it already has a `[trust]` section, add the key there.

```toml
[trust]
min_release_age = "72h"
```

Use one nonnegative whole number followed by `m` (minutes), `h` (hours), `d` (24-hour days) or `w` (seven days). For example, `"5h"` waits five hours and `"3d"` equals `"72h"`. Omitting the key or setting `"0h"` disables the delay. Signature settings are independent.

GitHub, GitLab and Forgejo profiles support this setting. Custom release profiles need a `published_at` JSONPath returning an ISO 8601 timestamp with a time zone. Direct, JSON, HTML and regex sources reject a nonzero delay.

Discovery selects the first matching release in API order old enough at refresh time. Missing or invalid dates make a release ineligible. If none qualify, rpmbridge reports the source as unavailable. Use `dnf rpmbridge check ID` for current details or `dnf rpmbridge list` for the cached status. Use `dnf --refresh check-upgrade` to refresh before the hourly cache expires.

The delay uses the publisher's release timestamp. Replacing a file in an existing release does not restart the timer. The delay also postpones security fixes.

## Source diagnostics

`list` reads cached status offline. Root and regular users have separate caches. Run `sudo dnf rpmbridge list` to see the status from system upgrades. An unchecked source has no recorded status for the current configuration and DNF target.

Release discovery follows API order. A warning identifies an earlier entry in the feed with RPMs outside the asset filter or a matching filename under a different tag. This can indicate a rename, another product or an intentional version pin. The configured filters still determine which packages DNF sees. Archive warnings do not disable repositories or change their URLs.

Run `dnf rpmbridge check ID` to inspect candidates. Use `dnf rpmbridge repair ID --dry-run` to preview a change. Repair considers one release and inspects at most five candidates using header ranges and external SHA-256. It offers an edit only for a single candidate with a compatible architecture and an unambiguous new filter. Review the package name and origin carefully, particularly for unsigned sources. A renamed package may require a separate installation. Multiple candidates, pinned checksums or simultaneous changes to both tag and filename may require manual editing.

Run `sudo dnf rpmbridge repair ID` to confirm the displayed change. As with other DNF commands, `-y` accepts the prompt. Repair edits one filter atomically, preserves comments and leaves trust settings unchanged. It never installs packages.

## Unavailable sources

During metadata preparation, rpmbridge skips an unavailable source for the current DNF operation with a warning. This includes connection failures, timeouts, missing remote files, HTTP 429, server failures, malformed release JSON and missing required release fields. To require a source, run `dnf --setopt=rpmbridge-myapp.skip_if_unavailable=false upgrade`. Use `dnf rpmbridge check myapp` to diagnose the failure.

Invalid configurations, failed certificate checks and corrupt metadata still raise errors. A failed refresh does not replace the previous cache. Use `dnf -C` to request cached metadata. DNF handles failures during the actual package download.

## Release profiles

The optional `project` field specifies the repository API path returning a boolean `archived` field. Normal refreshes reuse this response for up to 24 hours. An explicit check requests fresh status.

The installed profiles in `/usr/share/rpmbridge/profiles/` describe APIs returning a JSON array of releases. Copy a profile to `/etc/rpmbridge/profiles.d/custom.toml` and select it with `--provider custom` or `source.provider = "custom"`. A local profile takes precedence over an installed file of the same name. Refresh metadata after changing profiles.

```toml
host = "https://git.example.org"
path = "/api/v1/repos/{repository}/releases?limit=30&page={page}"
tag = "$.tag_name"
published_at = "$.published_at"
draft = "$.draft"
prerelease = "$.prerelease"
assets = "$.assets[*]"
name = "$.name"
link = "$.browser_download_url"
digest = "$.digest"
size = "$.size"
```

Use `{repository_encoded}` for APIs that require escaped slashes. Omit `{page}` for a single request. Paths for tag, draft, prerelease and assets are relative to a release. Paths for name, link, digest and size are relative to each asset. Draft, prerelease, size and digest are optional. The link must be an absolute HTTPS URL.

`source.host` overrides the profile's HTTPS API base. For GitHub Enterprise use the API base ending in `/api/v3`. The add command derives this suffix from the project URL for `--provider github` on custom domains. Codeberg uses the Forgejo profile. The `codeberg` alias defaults to codeberg.org. The `gitea` alias requires a host.
