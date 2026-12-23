# Source configuration v1

Place one TOML file per source in `/etc/rpmbridge/sources.d/`. A file named `example.toml` defines the source ID `example`. DNF sees up to two [shared repositories](commands.md#repository-selection) grouped by signature policy. Use ASCII letters, digits, hyphens and underscores in filenames. Use public HTTPS endpoints and keep credentials out of configuration files.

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

For release providers, `source.package = "myapp"` requires the exact RPM name in every selected header of the first matching release. A mismatch makes the entire source unavailable for this operation. The [add command](commands.md) sets this field automatically. Omit it for hand-written sources that intentionally provide several package names.

| source.provider | Required fields | Optional fields |
| --- | --- | --- |
| github | repository | host, tag, asset, include_prereleases, github_html |
| codeberg | repository | host, tag, asset, include_prereleases |
| gitlab | repository | host, tag, asset |
| forgejo, gitea | host, repository | tag, asset, include_prereleases |
| direct | url | |
| json | url, items, link | digest, size_path, template |
| html | url, selector | attribute, asset, template |
| regex | url, regex | asset, template |

Release providers search up to ten API pages for the first matching release, then collect up to three matching releases from that page in feed order. The default globs are `*` for tags and `*.rpm` for assets. Use `owner/project` for repository names. GitLab also accepts subgroups and defaults to `https://gitlab.com`. Set host to the HTTPS instance URL without a trailing slash.

### Version history

Set `release_limit` under `[source]` for GitHub, GitLab, Codeberg, Forgejo, Gitea or a custom release profile. The default is 3. Use 1 for the previous single-release behavior or up to 10 for a longer history. The limit counts matching releases, including the first. DNF orders the resulting packages by RPM epoch, version and release.

```toml
[source]
provider = "github"
repository = "owner/project"
asset = "myapp-*.${basearch}.rpm"
release_limit = 5
```

Only older builds matching the first release's RPM names and architectures are included. They require a SHA-256, size and HTTP range support even when preliminary full downloads are allowed. A missing checksum or unavailable older RPM can leave fewer versions. Conflicting checksums for the same NEVRA stop preparation. The 100 RPM limit applies across all selected releases.

A pinned checksum, fixed `checksum.length` or manual approval limits the source to one release. Direct URLs expose one file. JSON, HTML and regex sources can expose multiple versions through their existing selectors. See [version commands](commands.md#working-with-versions).

Set `include_prereleases = true` under `[source]` to consider both stable releases and prereleases. Tag and asset filters still apply. By default, discovery and diagnostics skip releases marked as prereleases. Drafts are always skipped.

This option requires a profile with a `prerelease` field. The built-in GitLab profile has no such field. Use `tag` to select a release channel when the project distinguishes channels by tag. rpmbridge does not infer prerelease status from version strings.

### Optional GitHub authentication

For system DNF operations, an administrator can put one [fine-grained personal access token](https://docs.github.com/en/authentication/keeping-your-account-and-data-secure/managing-your-personal-access-tokens) in `/etc/rpmbridge/github.token`. Use a dedicated, expiring token limited to public repositories with no write access. All system workers share the `rpmbridge` account and can read this file. Never use a token with private repository access. Keep it out of TOML, shell arguments and environment variables.

For initial setup, create the file once and paste the token as a single line in the editor.

```sh
sudo install -o root -g rpmbridge -m 0640 /dev/null /etc/rpmbridge/github.token
sudoedit /etc/rpmbridge/github.token
```

The token takes precedence over `github_html` for `provider = "github"` without a host override. Only project and release-list requests to `https://api.github.com` receive the token. Authenticated requests reject redirects. Update `source.repository` if a project moves. Ordinary user sessions keep using anonymous access and their own caches.

### GitHub release discovery

Public GitHub sources use HTML by default when no token is available. Set `github_html = false` under `[source]` to select REST explicitly. GitHub Enterprise and other host overrides always use their configured API.

```toml
[source]
provider = "github"
repository = "owner/project"
asset = "app-*.${basearch}.rpm"
```

The worker checks the first releases page and up to four asset lists (more if `release_limit` exceeds four). It pairs each RPM with the SHA-256 in its own row and probes the download URL for the exact size. GitHub can change the page markup, including prerelease badges. Use REST if prerelease exclusion is critical.

Unrecognized markup, a missing digest, an oversized document or HTTP 404/410 triggers a fresh search through the REST API. If the HTML search finds no matching package, REST handles deeper history. A configured `trust.min_release_age` always uses REST for the publication timestamp. Network errors and rate limits do not trigger a switch to REST.

The worker reads the archive notice from the same releases page. Successful HTML discovery uses no REST requests, even with `--refresh`. When the worker needs the anonymous GitHub API, it warns once per source per worker run that requests count against the shared IP quota.

### JSON and HTML sources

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

## Manual checksum approval

For one signed RPM with no published SHA-256, add the following to the source file.

```toml
[trust]
missing_checksum = "manual"
```

Keep the default checksum provider and leave `allow_full_download` and `allow_unsigned` off. Size and HTTP ranges are still required. Omit `source.digest` for JSON records without a digest field. A published checksum takes precedence. An invalid checksum still fails.

Use [approve](commands.md#when-the-publisher-provides-no-checksum) to create `/etc/rpmbridge/approvals.d/ID.toml`. Each source has one editable record with four strings. The exact `url`, `nevra` and `header_sha256` identify the candidate. The header hash covers the RPM prefix through the end of its main header. The `sha256` field pins the complete file. Both hashes use 64 lowercase hexadecimal digits. Preserve root ownership and worker read access when editing. An edit or deletion invalidates cached metadata on the next run. Delete the record to revoke approval. A changed URL, NEVRA or header requires a new approval when the digest is missing.

The root cache at `/var/cache/rpmbridge/approved/ID.rpm` holds one RPM per source, up to 2 GiB, outside the metadata budget. A new approval replaces it. Removing the source with `dnf rpmbridge remove` deletes both files. You can delete the cached RPM independently. DNF downloads the package normally if the file is absent, its digest differs or a custom download destination is used.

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
