# rpmbridge design decisions

rpmbridge targets projects that publish individual RPMs without repository metadata. Keep application-specific knowledge in TOML. Prefer a few examples of different publishing patterns over a maintained application catalog. Revisit a catalog if recurring requests justify the maintenance and there is a way to verify ownership and freshness.

## Boundaries

- `rpmbridge-core` is a static library without DNF dependencies. Configure with `-DWITH_DNF5=OFF` to build and test the core and worker independently.
- `src/dnf/commands/` implements the native DNF5 command plugin. Management commands mark the current DNF session in `pre_configure` so broken sources cannot block repairs. They delegate parsing, discovery and RPM inspection to the same worker as the automatic plugin.
- `src/core/profiles/` loads release mappings from TOML. `src/core/discovery/` suggests source globs. Never enable unsigned RPMs or full downloads automatically.
- `src/dnf/plugin.cpp` registers repositories in `post_base_setup` so CLI filters work. In `repos_configured`, it starts up to four workers and applies their results on the DNF thread. DNF owns dependency solving, full package downloads, signature checks and transactions.
- `src/worker/main.cpp` handles worker arguments, exit codes and exceptions. `src/core/prepare.cpp` coordinates one source. Root sessions launch the worker under the rpmbridge system account. Regular users retain their own UID and cache.
- `src/core/config/config.cpp` validates [TOML v1](configuration.md). Extend discovery and checksum selection independently in `src/core/providers/`. Keep v1 defaults compatible. Introduce a new schema version for incompatible changes.
- `src/core/net/` enforces HTTPS, timeouts, response limits and Range semantics. `src/core/rpm/` parses headers and writes standard repodata with absolute RPM URLs.
- `src/core/cache/` owns per-source writer locks, staging and atomic publication. The configuration hash selects the current generation. Release sources additionally require a v2 generation matching the SHA-256 of the effective profile. A profile change requires an online refresh. A fresh generation is reused for an hour. Offline mode requires a cache hit. Each generation includes a SHA-256 for repomd.xml. After upgrading from a version without this checksum, refresh each cache online before using offline mode. Refresh revalidates documents with ETags and reuses headers by SHA-256.
- Cleanup runs after publication, skips active DNF readers, and retires unused generations, headers, HTTP documents and obsolete configuration pointers after seven days. The current generation is retained. An interrupted worker leaves staging files for the next refresh.

## Worker privileges

The RPM installs a sysusers.d definition and requires `/usr/bin/setpriv`. Both DNF plugins use the same launcher. Root sessions clear supplementary groups, set the account UID and GID and request no new privileges before executing the worker. Missing credentials or launch errors abort the operation. Running the standalone test executable directly bypasses the plugin launcher.

The plugin shares a temporary group-readable copy of the source file. System workers share one UID and use per-source directories under `/var/cache/rpmbridge/work`. Existing root-owned caches stay in place. Run `sudo dnf makecache` after upgrading before using offline mode. Local profile overrides must be readable by the worker.

DNF reads a private snapshot of the index and three metadata files. The client checks the generation path and opens regular files without following symlinks, with a 64 MiB limit per file. The client parses the index with libxml2, rejects DTDs and unexpected metadata paths, and rechecks the index and data checksums on the bytes it copies. These checks detect corruption. The snapshot outlives repository loading. Treat the worker's generated metadata as external input. UID separation does not isolate sources from one another or authenticate the publisher.

## C++ conventions

Keep shared types and helpers in `rpmbridge` and the DNF-independent library in `rpmbridge::core`. Use `rpmbridge::dnf` for the repository plugin, `rpmbridge::dnf::commands` for CLI commands and `rpmbridge::dnf::worker` for the worker client. Keep `main` and the exported C entry points in the global namespace. Use anonymous namespaces for translation-unit helpers. CMake supplies the plugin and package version. Build RPMs through `packaging/build-rpm.sh` to expand the spec template.

Build in C++23 mode with compiler extensions disabled. Prefer standard library types, scoped ownership and typed arguments. Keep foreign API types at the boundary. In particular, keep libdnf5 access on the DNF thread and never pass a shell command to the worker.

Workspace permissions and account selection live in `src/dnf/workspace.cpp`. Snapshot input checks live in `src/dnf/snapshot.cpp`. Both plugins use the typed worker client in `src/dnf/run.cpp`. It calls GLib's synchronous argument-vector API with a fixed executable. GLib is already a dependency of the Fedora stack. Only an explicit unavailable status can skip a source. Launch failures, abnormal termination and other errors propagate to the caller.

Use the project LLVM-based format and the focused analyzer, bugprone, performance and modernization checks in `.clang-tidy`. The C++ standard is set in CMake. The formatting tool's language setting only controls parsing.

## Verification

Run `tools/check-cpp.sh` after C++ changes. It checks formatting and runs clang-tidy against `build/compile_commands.json`. Use `tools/clangd-container.sh CONTAINER SOURCE_DIR` to refresh the host database and exported headers after changing a container build's sources or dependencies.

GoogleTest is a build-only dependency for unit tests. Configure with `-DBUILD_TESTING=OFF` to omit the tests and GoogleTest. Run `ctest --test-dir build --output-on-failure` for offline checks or add `-R Discovery` to run only the discovery suite. Run `./build/core_tests` directly from the project root. CTest sets that working directory automatically.

Store sample documents and source configurations in `tests/fixtures/`. Keep the expected results in the tests. The test runner uses the repository's `profiles/` directory and ignores system profile overrides.

Run `tests/native.sh` only in a clean Fedora 45 test container with the plugin installed. This test installs and upgrades a signed RPM.

In a disposable Podman container with Node.js, OpenSSL, ca-certificates and the matching plugin installed, run the following from the source directory. Supply an RPM built for the host architecture with a package name absent from the source directory. The test temporarily trusts a local test certificate inside the container.

```sh
node tests/https.mjs /path/to/fixture.rpm ./build/prepare --dnf
```

The loopback server tests failed ranges, damaged headers, concurrent workers, HTTP 304, offline recovery and cleanup. Omit `--dnf` to test the worker alone.

Add `--transaction` alongside `--dnf` to test signature enforcement with an unsigned RPM whose dependencies are installed. Use a package absent from the RPM database. DNF runs the transaction with `tsflags=test`.

## Resource limits and isolation

Workers have a 180 second wall timeout, 120 seconds of CPU time, a 1 GiB address space limit and a 2 GiB limit per output file. Lower inherited limits remain in force. ASan builds omit the address space cap because of their shadow mapping. File limits do not bound total disk usage. HTTP documents have an 8 MiB limit. For a profile ending in `?per_page=30&page={page}`, an oversized page triggers a retry at the same offset with ten releases per page within the ten-request budget.

Each system worker runs under the same service account. A separate mount namespace or per-source sandbox could further isolate caches. That would need testing with DNS, TLS trust stores, local profiles and unprivileged containers. Current checks do not protect one source from a compromised worker running under the same UID.

## Extended container tests

Use a disposable Fedora container with the installed plugins, worker, and system account. The signed test imports a temporary public key into the container RPM database and installs and removes a fixture. Use a fresh key for each run. Install rpm-build, rpm-sign and gnupg2 for fixture creation.

```sh
tests/signed-fixtures.sh /tmp/test-rpms
node tests/https.mjs /path/to/fixture.rpm ./build/prepare --dnf --signed /tmp/test-rpms
```

Add `--benchmark` with GNU time installed for local cold, warm, cache-only, refresh and outage measurements. The harness reports elapsed time, HTTP request counts and the maximum RSS reported by time. RSS does not sum concurrent workers. Use an otherwise empty sources directory.

For core and worker instrumentation, use GCC with libasan, libubsan and gcov. The discovery test needs the installed profiles. Run from the project root.

```sh
cmake -B instrument -GNinja -DWITH_DNF5=OFF \
  -DCMAKE_CXX_FLAGS="-g1 -fsanitize=address,undefined -fno-omit-frame-pointer --coverage"
cmake --build instrument
export ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1
ctest --test-dir instrument --output-on-failure
node tests/https.mjs /path/to/fixture.rpm ./instrument/prepare --worker-discovery
gcov -n instrument/CMakeFiles/rpmbridge-core.dir/src/core/{*,*/*}.gcno \
    instrument/CMakeFiles/rpmbridge-index.dir/src/core/common/*.gcno \
    instrument/CMakeFiles/prepare.dir/src/worker/*.gcno
```
