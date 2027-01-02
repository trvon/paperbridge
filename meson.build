project('paperbridge', 'cpp', version: files('version.txt'), meson_version: '>=1.1', default_options: ['cpp_std=c++23', 'warning_level=3', 'werror=true'])

add_project_arguments('-DPAPERBRIDGE_VERSION="' + meson.project_version() + '"', language: 'cpp')

# conan/hardened has the same flags for the libraries.
cpp = meson.get_compiler('cpp')
if not cpp.compiles('#include <stop_token>\nstd::stop_token t;\n', name: 'std::stop_token')
  if cpp.has_argument('-fexperimental-library')
    add_project_arguments('-fexperimental-library', language: 'cpp')
  endif
endif
if get_option('hardened')
  add_project_arguments(cpp.get_supported_arguments(
    '-fstack-protector-strong', '-ftrivial-auto-var-init=zero', '-fstrict-flex-arrays=3',
    '-Wformat=2', '-Wimplicit-fallthrough', '-Wshadow'), language: 'cpp')
  if get_option('optimization') not in ['0', 'plain']
    add_project_arguments(cpp.get_supported_arguments('-ffunction-sections', '-fdata-sections'), language: 'cpp')
    if host_machine.system() == 'darwin'
      add_project_link_arguments(cpp.get_supported_link_arguments('-Wl,-dead_strip'), language: 'cpp')
    elif host_machine.system() == 'linux'
      add_project_link_arguments(cpp.get_supported_link_arguments('-Wl,--gc-sections'), language: 'cpp')
    endif
  endif
  if host_machine.system() == 'linux'
    # Unused or not supported on macOS.
    add_project_arguments(cpp.get_supported_arguments(
      '-fstack-clash-protection', '-fcf-protection=full', '-mbranch-protection=standard'), language: 'cpp')
    add_project_link_arguments(cpp.get_supported_link_arguments(
      '-Wl,-z,relro', '-Wl,-z,now', '-Wl,-z,noexecstack'), language: 'cpp')
  endif
  # The sanitizers do these checks themselves, and report more.
  if get_option('b_sanitize') == 'none'
    # Meson sets the fast mode of libc++ itself.
    add_project_arguments('-U_LIBCPP_HARDENING_MODE', '-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE',
      '-U_GLIBCXX_ASSERTIONS', '-D_GLIBCXX_ASSERTIONS=1', language: 'cpp')
    if cpp.get_id() == 'clang'
      # Undefined behavior stops the program. No runtime library is needed.
      add_project_arguments('-fsanitize=bounds,integer-divide-by-zero,return,shift,signed-integer-overflow,unreachable',
        '-fsanitize-trap=all', language: 'cpp')
    endif
    if get_option('optimization') not in ['0', 'plain']
      add_project_arguments('-U_FORTIFY_SOURCE', '-D_FORTIFY_SOURCE=3', language: 'cpp')
    endif
  endif
endif

guide = import('fs').read('docs/skill.md')
assert(not guide.contains(')pbGuide"'), 'Choose a different guide raw string delimiter')
configure_file(input: 'src/cli/skill.hpp.in', output: 'skill.hpp', configuration: {'GUIDE': guide})
python = find_program('python3')
contract = custom_target(input: ['scripts/dev/mcp_contract.py', 'src/cli/contract.json'], output: 'contract.hpp',
  command: [python, '-B', '@INPUT0@', '--header', '@OUTPUT@'],
  depend_files: ['scripts/dev/reference_contract.py', 'tests/fixtures/research-contract.json'])

headers = include_directories('include')
core = static_library('paperbridge-core', 'src/app/open.cpp', 'src/app/document.cpp', 'src/app/discovery.cpp', 'src/app/vox.cpp', 'src/app/address.cpp',
  include_directories: headers,
  gnu_symbol_visibility: 'hidden',
  dependencies: dependency('libutf8proc'))
core_dep = declare_dependency(link_with: core, include_directories: headers)

platform = [host_machine.system() == 'windows' ? 'src/platform/windows.cpp' : 'src/platform/posix.cpp']
platform_libraries = []
windows_res = []
if host_machine.system() == 'windows'
  windows_res = [import('windows').compile_resources('src/platform/windows.rc', depend_files: 'src/platform/windows.manifest')]
  platform_libraries = [cpp.find_library('ws2_32'), cpp.find_library('advapi32'), cpp.find_library('user32')]
endif
sqlite3_dep = dependency('sqlite3', version: '>=3.31')
blake3_dep = dependency('libblake3')
curl_dep = dependency('libcurl', version: '>=7.85')
threads_dep = dependency('threads')
toml_dep = dependency('tomlplusplus', version: '>=3.4', include_type: 'system')
json_dep = dependency('nlohmann_json', include_type: 'system')

storage = static_library('paperbridge-storage', platform, 'src/app/policy.cpp', 'src/app/settings.cpp', 'src/app/corpus.cpp', 'src/app/import.cpp', 'src/app/pdf.cpp',
  gnu_symbol_visibility: 'hidden',
  dependencies: [platform_libraries, core_dep, threads_dep, sqlite3_dep, blake3_dep, curl_dep, toml_dep, json_dep])
storage_dep = declare_dependency(link_with: storage, include_directories: headers,
  dependencies: [platform_libraries, core_dep, threads_dep, sqlite3_dep, blake3_dep, curl_dep, toml_dep, json_dep])

schemas_lib = static_library('paperbridge-schemas', contract, 'src/cli/schemas.cpp',
  gnu_symbol_visibility: 'hidden',
  dependencies: [core_dep, json_dep])

candidate = executable('paperbridge-cpp', 'src/cli/main.cpp', 'src/cli/console.cpp', 'src/cli/changes.cpp', 'src/cli/config.cpp', 'src/cli/browser.cpp', 'src/cli/fetch.cpp', 'src/cli/completions.cpp', 'src/cli/update.cpp', 'src/cli/mcp.cpp', 'src/app/records.cpp', 'src/app/corpus_ops.cpp', 'src/app/fetch.cpp', 'src/app/pages.cpp', 'src/app/devtools.cpp', 'src/app/browser.cpp',
  'src/app/transfer.cpp', 'src/app/grimmory.cpp', 'src/app/library.cpp', 'src/app/providers.cpp', 'src/app/doi.cpp', 'src/app/bibliographic.cpp', 'src/app/scholarly.cpp', 'src/app/catalogs.cpp', 'src/app/keyed.cpp', 'src/app/external.cpp', 'src/app/research.cpp', 'src/app/workspace.cpp', 'src/app/yams.cpp', 'src/app/mirror.cpp', 'src/app/structure.cpp', 'src/app/grobid.cpp', 'src/app/scaffold.cpp', 'src/app/readaloud.cpp', 'src/app/access.cpp', 'src/app/citations.cpp', 'src/app/citegraph.cpp', 'src/app/writes.cpp', 'src/app/identity.cpp', 'src/app/remote_document.cpp', 'src/app/pdftext.cpp', windows_res,
  install: true,
  install_tag: 'runtime',
  gnu_symbol_visibility: 'hidden',
  link_with: [schemas_lib],
  dependencies: [storage_dep, dependency('zpdf'), dependency('libutf8proc'),
                 dependency('pugixml', include_type: 'system'),
                 dependency('CLI11', include_type: 'system')])

open_tests = executable('open-tests', 'tests/cpp/open.cpp',
  dependencies: [core_dep, dependency('catch2-with-main', version: '>=3', include_type: 'system')])
test('open contract', open_tests)
platform_tests = executable('platform-tests', 'tests/cpp/platform.cpp', platform, windows_res, include_directories: headers,
  dependencies: [platform_libraries, dependency('threads'), dependency('catch2', version: '>=3', include_type: 'system')])
test('platform', platform_tests)
yams_tests = executable('yams-tests', 'tests/cpp/yams.cpp', 'src/app/yams.cpp',
  dependencies: [storage_dep, dependency('catch2-with-main', version: '>=3', include_type: 'system')])
test('yams hardening', yams_tests)
if get_option('hardened')
  test('hardened', python, args: ['-B', files('tests/cpp/hardened.py'), candidate])
endif
test('MCP contract', python, args: ['-B', files('scripts/dev/mcp_contract.py')])
test('offline policy', python, args: [files('tests/cpp/policy.py'), candidate])
test('offline discovery', python, args: [files('tests/cpp/discovery.py'), candidate])
test('Grimmory OPDS', python, args: [files('tests/cpp/grimmory.py'), candidate])
test('provider replay', python, args: ['-B', files('tests/cpp/providers.py'), candidate])
test('citations', python, args: ['-B', files('tests/cpp/citations.py'), candidate])
test('PDF fallback', python, args: ['-B', files('tests/cpp/pdf.py'), candidate])
test('corpus import', python, args: ['-B', files('tests/cpp/imports.py'), candidate], timeout: 180)
replace_tests = executable('replace-paper', 'tests/cpp/replace.cpp',
  dependencies: [storage_dep])
test('corpus replacement', python, args: ['-B', files('tests/cpp/replace.py'), candidate, replace_tests], timeout: 180)
test('paper fetch', python, args: ['-B', files('tests/cpp/fetch.py'), candidate], timeout: 90)
test('GROBID', python, args: ['-B', files('tests/cpp/grobid.py'), candidate], timeout: 120)
test('automatic storing', python, args: ['-B', files('tests/cpp/mirror.py'), candidate], timeout: 90)
test('settings', python, args: ['-B', files('tests/cpp/settings.py'), candidate])
test('update', python, args: ['-B', files('tests/cpp/update.py'), candidate])
test('completions', python, args: ['-B', files('tests/cpp/completions.py'), candidate])
test('browser commands', python, args: ['-B', files('tests/cpp/browser.py'), candidate], timeout: 90)
test('paper commands', python, args: ['-B', files('tests/cpp/papers.py'), candidate], timeout: 90)
test('offline resilience', python, args: ['-B', files('tests/cpp/offline_resilience.py'), candidate], timeout: 60)
test('library changes', python, args: ['-B', files('tests/cpp/writes.py'), candidate])
saved = 'tests/fixtures/rust-2.5.0/'
test('Rust answers', python, args: ['-B', files('scripts/dev/mcp_parity.py'), '--writes', files(saved + 'mcp.json.gz'), candidate,
  '--expect', files(saved + 'mcp-verdicts.json')], timeout: 90)
test('MCP stdio', python, args: ['-B', files('tests/cpp/mcp.py'), candidate])

if get_option('simeon_title')
  subdir('tools/simeon-title')
endif
