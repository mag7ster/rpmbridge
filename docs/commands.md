# rpmbridge commands

Use `dnf rpmbridge --help` or `dnf rpmbridge add --help` for local help. Management commands work even when a configured repository cannot refresh.

## Add a release source

```sh
dnf rpmbridge add https://github.com/owner/project --dry-run
sudo dnf rpmbridge add https://github.com/owner/project
```

GitHub, GitLab.com, Codeberg and Gitea.com are detected by URL. Use a project URL, including any GitLab subgroup path.

| Option | Effect |
| --- | --- |
| `--dry-run` | Print the proposed source without saving |
| `--provider NAME` | Choose a release profile for a self-hosted service, such as `gitlab` or `forgejo` |
| `--asset GLOB` | Select one RPM, for example `'myapp-*.${basearch}.rpm'` |
| `--tag GLOB` | Restrict release tags, for example `'v*-stable'` |
| `--checksum-url URL` | Supply a SHA-256 manifest URL or a path relative to the RPM |
| `--allow-unsigned` | Disable RPM signature checks for this source and future updates. [Review the risks](configuration.md#checksums-and-trust) first. |

`dnf rpmbridge add URL` reads releases and RPM headers, prints a suggested TOML file and asks before saving. The package name determines the source ID, with punctuation other than hyphens replaced by underscores. Existing IDs are never overwritten. Review inferred globs before saving. An exact filename or tag can prevent updates. The generated `source.package` limits the repository to the detected RPM name.

## Manage existing sources

Use the source ID in the first column of `dnf rpmbridge list`.

| Command after `dnf rpmbridge` | Action |
| --- | --- |
| `list` | Show source IDs, state, repository and cached status |
| `info ID` | Display the path and TOML |
| `validate ID` | Check the TOML and profile offline |
| `check ID` | Refresh diagnostics and inspect RPM headers and signature presence |
| `approve ID` | Download a signed RPM once, review its SHA-256 and save an [approval](configuration.md#manual-checksum-approval) |
| `repair ID [--dry-run]` | Preview a filter change and ask before saving |
| `disable ID` | Rename the file to `ID.toml.disabled` |
| `enable ID` | Validate and restore the file |
| `remove ID` | Confirm removal of the file and its system cache. Installed packages stay in place |

Use sudo for changes. For example, run `sudo dnf rpmbridge disable myapp` to pause updates. Signature presence does not establish trust. DNF verifies packages during a transaction.

## When the publisher provides no checksum

For a single RPM with no discoverable digest, `add` proposes `missing_checksum = "manual"`. Review the generated TOML. An install or upgrade that selects a pending package stops the entire transaction before downloads. Other transactions can proceed.

```sh
sudo dnf rpmbridge approve myapp
sudo dnf install myapp
```

Retry `sudo dnf upgrade` if you were updating. The first prompt authorizes one full transfer. Check the URL, NEVRA, size and digest before accepting the second prompt. A locally computed digest only records the downloaded bytes. Compare against an independent value when available. DNF still verifies the RPM signature during the transaction. The command rejects `-y`.

## Working with versions

After upgrading from 0.2.x, refresh once to populate the history of existing sources.

```sh
dnf --refresh repoquery --available myapp
dnf list --showduplicates myapp
sudo dnf downgrade myapp
sudo dnf reinstall myapp
sudo dnf distro-sync myapp
```

Pass a specific NEVRA from `repoquery` to `install`, `downgrade` or `download` to select an exact build. For an installed package, `downgrade` selects a lower version and `reinstall` needs the installed version. `distro-sync` can upgrade or downgrade packages across enabled repositories.

DNF history can undo an upgrade with `sudo dnf history undo ID` if the old package and its dependencies are still available. Review the entire transaction before confirming. The [release limit](configuration.md#version-history) controls discovery. rpmbridge does not archive deleted packages. Older versions can contain known vulnerabilities.

## Source diagnostics

`list` reads cached status offline. Root and regular users have separate caches. Run `sudo dnf rpmbridge list` to see the status from system upgrades. An unchecked source has no recorded status for the current configuration and DNF target.

Release discovery follows API order. A warning identifies an earlier entry in the feed with RPMs outside the asset filter or a matching filename under a different tag. This can indicate a rename, another product or an intentional version pin. The configured filters still determine which packages DNF sees. Archive warnings do not disable repositories or change their URLs.

Run `dnf rpmbridge check ID` to inspect candidates. Use `dnf rpmbridge repair ID --dry-run` to preview a change. Repair considers one release and inspects at most five candidates using header ranges and external SHA-256. It offers an edit only for a single candidate with a compatible architecture and an unambiguous new filter. Review the package name and origin carefully, particularly for unsigned sources. Repair preserves `source.package` and rejects a different RPM name. Review a legitimate rename manually before editing the source. Multiple candidates, pinned checksums or simultaneous changes to both tag and filename may require manual editing.

Run `sudo dnf rpmbridge repair ID` to confirm the displayed change. As with other DNF commands, `-y` accepts the prompt. Repair edits one filter atomically, preserves comments and leaves trust settings unchanged. It never installs packages.

## Repository selection

DNF lists `rpmbridge` for sources that require RPM signatures and `rpmbridge-unsigned` for sources with `trust.allow_unsigned = true`. Each repository appears only when it has enabled sources. Listing repositories, even with `--refresh`, requires no network requests from rpmbridge.

Old per-source repository IDs such as `rpmbridge-myapp` no longer exist. Update scripts and DNF overrides that use them. Configuration filenames and source IDs stay the same.

```sh
dnf rpmbridge list
dnf --repo='rpmbridge*' repoquery --available
sudo dnf --disable-repo=rpmbridge-unsigned upgrade
sudo dnf rpmbridge disable myapp
```

DNF history identifies the group. Use `dnf rpmbridge check ID` to see the RPM names and URLs a source offers. Disabling an individual source persists until you run `sudo dnf rpmbridge enable ID`.

Within a group, identical NEVRA and SHA-256 values yield one package from the first source ID in lexical order. Different digests for the same NEVRA stop preparation. A matching NEVRA across signature policies also stops preparation. Disable one of the conflicting sources or narrow its filters. If two selected packages share the same DNF download path, install them in separate transactions.

## Unavailable sources

rpmbridge inherits DNF5's [`skip_if_unavailable`](https://dnf5.readthedocs.io/en/latest/dnf5.conf.5.html) setting. If a source cannot refresh its metadata, `true` skips only that source for the current operation with a warning and `false` stops the command. The same policy applies to missing metadata in cache-only mode. Defaults vary by distribution and repository.

Use `dnf --setopt=skip_if_unavailable=false upgrade` to set the global policy for one run or `dnf --setopt=rpmbridge.skip_if_unavailable=false upgrade` to require every enabled source in the signed group. Repository settings take precedence. Use `dnf rpmbridge check myapp` to diagnose the failure.

The same policy applies to HTTP 429 and rate-limited HTTP 403 responses. The worker reports a retry time. A failed refresh never silently substitutes an older snapshot.

Each source remembers the cooldown for metadata documents by origin, separately for authenticated and anonymous requests. Even `--refresh` respects this delay. It defaults to one minute and is capped at one day. Separate sources and machines can still consume a shared IP quota.

Invalid configurations, failed certificate checks and corrupt metadata still raise errors. A failed refresh does not replace the previous cache. Use `dnf -C --repo=rpmbridge repoquery` to query cached metadata. After upgrading from a cache without an index checksum, run `dnf makecache` once for each user who needs offline access, including root. DNF handles failures during the actual package download.
