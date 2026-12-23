# Working on rpmbridge

## Before changing user-visible behavior

- Check how stock DNF5 handles the same operation. Use upstream documentation or source and reproduce uncertain behavior in a disposable Fedora container. Distinguish DNF semantics from repository policy.
- Before adding a TOML key, default or hard limit, compare alternatives including existing DNF controls. Explain the trade-off to the user before implementation. Justify numbers with measurements or a documented constraint and label untested assumptions explicitly.
- Test the failure case that motivated the change and a realistic counterexample. For version history, cover skipped releases, unavailable artifacts, changed trust settings and cold, warm and offline caches. Measure requests and latency when changing discovery.
- Record consequential decisions, evidence and remaining limitations in `docs/design.md`. Avoid turning a provisional choice into a public configuration contract while the underlying behavior is still uncertain.

## Development

- Target DNF5 and C++23. Keep the static core independent of DNF. See [design decisions](docs/design.md) for plugin boundaries and integration tests.
- Format changed C++ files with `clang-format -i`. Run `tools/check-cpp.sh` before finishing. Use the project’s `.clang-format` and `.clang-tidy` files.
- Keep the compilation database in `build/compile_commands.json` current when moving files or changing dependencies. For container builds refresh host headers with `tools/clangd-container.sh CONTAINER SOURCE_DIR`.
- Test configuration and discovery offline with CTest. Run transaction tests only in disposable containers. Keep signature checks enabled and require explicit opt-in for full preliminary downloads.
- Keep the README short and in English. Put configuration details and development notes in `docs/`.
