# C++ on Linux and Windows

State on 2026-12-24. Everything that depends on the system is in `src/platform/`
(`posix.cpp`, `windows.cpp`) behind `include/paperbridge/app/platform.hpp`.

| System | How it was tested | Result |
| --- | --- | --- |
| macOS ARM | on the machine, Debug and Release | 23 of 23 tests |
| macOS ARM and Intel releases for macOS 14 | on the machine; Intel by Rosetta | 23 of 23 tests |
| macOS ARM | ASan with UBSan, TSan | 17 Python suites, platform and open tests pass |
| Linux ARM | Ubuntu 22.04 container, native | 23 of 23 tests |
| Linux x64 | the same container, emulated by Rosetta | 23 of 23 tests |
| Windows x64 | built on macOS, run by Wine 9 in an emulated container | 20 of 20 suites |

**Windows itself was not tested.** Wine is another implementation of its interface.
The release job has to repeat the suites on Windows. No fetch was tested in a real
Chrome on Linux or Windows.

```sh
scripts/dev/macos/build.sh arm64                      # or x86_64
scripts/dev/linux/test.sh linux/arm64                 # or linux/amd64
LLVM_MINGW=DIR scripts/dev/windows/test.sh [SUITE...]  # logs in target/windows-logs
```

## Needs

- Linux: glibc 2.34 (Ubuntu 22.04, Debian 12, RHEL 9). The C++ library, OpenSSL,
  curl and SQLite are linked in. Certificates come from the system. Rust 2.5.0 is
  built on the same Ubuntu, but its glibc need was not compared.
- macOS 14. `scripts/dev/macos/build.sh` sets this. `install-cpp.sh` builds only for the
  system of the machine. Rust 2.5.0 ran on macOS 11.
- Windows: Windows 10 with the Universal C Runtime. TLS is Schannel.

## Differences on Windows

| Subject | Windows |
| --- | --- |
| Settings, papers | under `%APPDATA%`; `XDG_*` first if set |
| Locks | `LockFileEx` on `.paperbridge.lock`, which stays. The system releases it after a crash. A lock made of the file's existence would not be (failing `CorpusImport` mutation) |
| Private files | an access list for this account instead of mode 600 |
| Helper programs | in a Job object, so nothing they start outlives them. `.bat` and `.cmd` are refused: `cmd.exe` would read their arguments again |
| Links | a junction counts as a link |

## Skipped in Wine

Shell-script helpers, links, permission bits and Ctrl-C to one process: 42 tests in
14 suites. The 27 tests with a real Chrome are off on every system. `tests/cpp/windows.py` gives the reason for each. `platform.cpp` checks the
Windows form of locks, access lists, Job objects and time limits.

## Bugs found

- Release builds for macOS ran only on the macOS version of the build machine.
- An absolute path was one that starts with `/`, in `pdftotext` and Grimmory settings.
- CLI11 read `/x` as an option.
- Zig's runtime brings a stack guard with a fixed value on Windows too. Its symbols
  are renamed and the program uses the one of the C runtime.

## Emulator problems, not ours

Each was repeated without any Paperbridge code.

- Rosetta ends programs in Wine that use sockets: `rosetta error: invalid gdt
  selector index`. Small Python programs died 5 to 12 times in 12. `run.sh` repeats
  a suite only after this message, says so and keeps the log. In the last run of
  each suite no repeat was needed.
- `posix_spawn` of a missing program succeeds. We now check the file first.
- A one-shot handler (`SA_RESETHAND`) does not stop Ctrl-C from ending a program that
  waits in `poll`. Our handler now counts instead, as on Windows.
- Python in Wine cannot write to a file as its standard output, and Wine's services
  hold a pipe open.
