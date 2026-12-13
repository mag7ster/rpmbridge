# Working on rpmbridge

- Target DNF5 and C++20. Keep the static core independent of DNF. See [design decisions](docs/design.md) for plugin boundaries and integration tests.
- Format changed C++ files with `clang-format -i`. Run `tools/check-cpp.sh` before finishing. Use the project’s `.clang-format` and `.clang-tidy` files.
- Keep the compilation database in `build/compile_commands.json` current when moving files or changing dependencies. For container builds refresh host headers with `tools/clangd-container.sh CONTAINER SOURCE_DIR`.
- Test configuration and discovery offline with CTest. Run transaction tests only in disposable containers. Keep signature checks enabled and require explicit opt-in for full preliminary downloads.
- Keep the README short and in English. Put configuration details and development notes in `docs/`. The earlier prototype lives in `prototype/`.
