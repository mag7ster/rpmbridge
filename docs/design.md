# rpmbridge design decisions

rpmbridge targets projects that publish individual RPMs without repository metadata. Keep application-specific knowledge in TOML. Prefer a few examples of different publishing patterns over a maintained application catalog. Revisit a catalog if recurring requests justify the maintenance and there is a way to verify ownership and freshness.

## Boundaries

- `src/dnf/` registers repositories in `post_base_setup` so CLI filters work. In `repos_configured`, it starts up to four workers and applies their results on the DNF thread. DNF owns dependency solving, full package downloads, signature checks and transactions.
- `src/main.cpp` handles worker arguments, exit codes and exceptions. `src/prepare.cpp` coordinates one source. The worker isolates parser failures but runs with the caller's privileges.
- `src/config.cpp` validates [TOML v1](configuration.md). Extend discovery and checksum selection independently in `src/providers/`. Keep v1 defaults compatible. Introduce a new schema version for incompatible changes.
- `src/net/` enforces HTTPS, timeouts, response limits and Range semantics. `src/rpm/` parses headers and writes standard repodata with absolute RPM URLs.
- `src/cache/` owns per-source writer locks, staging and atomic publication. The configuration hash selects the current generation. A fresh generation is reused for an hour. Offline mode requires a cache hit. Refresh revalidates documents with ETags and reuses headers by SHA-256.
- Cleanup runs after publication, skips active DNF readers, and retires unused generations, headers, HTTP documents and obsolete configuration pointers after seven days. The current generation is retained. An interrupted worker leaves staging files for the next refresh.

## Verification

Run `ctest --test-dir build --output-on-failure` for offline checks. Run `tests/native.sh` only in a clean Fedora 45 test container with the plugin installed. This test installs and upgrades a signed RPM.

In a disposable Podman container with Node.js, OpenSSL, ca-certificates and the matching plugin installed, run the following from the source directory. Supply any valid RPM fixture. The test temporarily trusts a local test certificate inside the container.

```sh
node tests/https.mjs /path/to/fixture.rpm ./build/prepare --dnf
```

The loopback server tests failed ranges, damaged headers, concurrent workers, HTTP 304, offline recovery and cleanup. Omit `--dnf` to test the worker alone.

## Next steps

Measure warm and cold startup with many sources. Test disk exhaustion and interrupted publication. Keep distribution work separate until explicitly requested.
