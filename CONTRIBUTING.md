# Contributing

## Build

Needs Conan 2, Meson, Ninja, Python 3, Zig 0.15 to 0.17 and Clang. On Linux Clang 20 with libc++.

```bash
conan install . -of target/cpp-deps -s build_type=Debug --build=missing
export PKG_CONFIG_PATH="$PWD/target/cpp-deps"
meson setup target/cpp-debug --buildtype=debug
meson compile -C target/cpp-debug
meson test -C target/cpp-debug
```

One suite: `python3 -B tests/cpp/papers.py target/cpp-debug/paperbridge-cpp`.

`git config core.hooksPath .githooks` checks the format before each commit.

## Before a pull request

```bash
meson test -C target/cpp-debug
ruff check tests/cpp
actionlint
```

Changes to threads, parsing or memory also need the address and thread sanitizers:

```bash
meson setup target/cpp-asan --buildtype=debugoptimized -Db_sanitize=address,undefined -Db_lundef=false
meson setup target/cpp-tsan --buildtype=debugoptimized -Db_sanitize=thread -Db_lundef=false
```

Other systems, from macOS or Linux with Docker:

```bash
scripts/dev/linux/test.sh linux/amd64                    # or linux/arm64
LLVM_MINGW=DIR scripts/dev/windows/test.sh               # Wine, not real Windows
```

## Rules

- Tests use no network, no real library and no real Chrome. They start their own server on this
  computer and a temporary home.
- A change to a command, option, error or tool is reviewed against
  [cli-design.md](docs/design/cli-design.md) and [llm-interface.md](docs/design/llm-interface.md),
  and the [guide](docs/skill.md) changes with it. A test compares the guide with the program.
- Errors say what to do next.
- paperbridge returns text for Vox and does not call it.
