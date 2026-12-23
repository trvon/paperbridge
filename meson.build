project('paperbridge', 'cpp', version: '3.0.0-dev', meson_version: '>=1.1', default_options: ['cpp_std=c++23', 'warning_level=3', 'werror=true'])

add_project_arguments('-DPAPERBRIDGE_VERSION="' + meson.project_version() + '"', language: 'cpp')

guide = import('fs').read('docs/skill-next.md')
assert(not guide.contains(')pbGuide"'), 'Choose a different guide raw string delimiter')
configure_file(input: 'src/cli/skill.hpp.in', output: 'skill.hpp', configuration: {'GUIDE': guide})
python = find_program('python3')
contract = custom_target(input: ['scripts/dev/mcp_contract.py', 'src/cli/contract.json'], output: 'contract.hpp',
  command: [python, '-B', '@INPUT0@', '--header', '@OUTPUT@'],
  depend_files: ['scripts/dev/reference_contract.py', 'tests/fixtures/research-contract.json'])

headers = include_directories('include')
core = static_library('paperbridge-core', 'src/app/open.cpp', 'src/app/document.cpp', 'src/app/discovery.cpp', 'src/app/vox.cpp',
  include_directories: headers,
  dependencies: dependency('libutf8proc'))
core_dep = declare_dependency(link_with: core, include_directories: headers)

candidate = executable('paperbridge-cpp', contract, 'src/cli/main.cpp', 'src/cli/console.cpp', 'src/cli/changes.cpp', 'src/cli/mcp.cpp', 'src/cli/schemas.cpp', 'src/app/policy.cpp', 'src/app/corpus.cpp', 'src/app/import.cpp', 'src/app/records.cpp', 'src/app/fetch.cpp', 'src/app/pages.cpp', 'src/app/devtools.cpp',
  'src/app/transfer.cpp', 'src/app/grimmory.cpp', 'src/app/library.cpp', 'src/app/providers.cpp', 'src/app/doi.cpp', 'src/app/bibliographic.cpp', 'src/app/scholarly.cpp', 'src/app/catalogs.cpp', 'src/app/keyed.cpp', 'src/app/external.cpp', 'src/app/research.cpp', 'src/app/workspace.cpp', 'src/app/structure.cpp', 'src/app/scaffold.cpp', 'src/app/readaloud.cpp', 'src/app/access.cpp', 'src/app/citations.cpp', 'src/app/writes.cpp', 'src/app/identity.cpp', 'src/app/remote_document.cpp', 'src/app/pdf.cpp', 'src/app/pdftext.cpp',
  dependencies: [core_dep, dependency('zpdf'), dependency('libutf8proc'), dependency('threads'), dependency('sqlite3', version: '>=3.31'),
                 dependency('libcurl', version: '>=7.85'), dependency('libblake3'),
                 dependency('pugixml', include_type: 'system'),
                 dependency('CLI11', include_type: 'system'),
                 dependency('tomlplusplus', version: '>=3.4', include_type: 'system'),
                 dependency('nlohmann_json', include_type: 'system')])

open_tests = executable('open-tests', 'tests/cpp/open.cpp',
  dependencies: [core_dep, dependency('catch2-with-main', version: '>=3', include_type: 'system')])
test('open contract', open_tests)
test('MCP contract', python, args: ['-B', files('scripts/dev/mcp_contract.py')])
test('offline policy', python, args: [files('tests/cpp/policy.py'), candidate])
test('offline discovery', python, args: [files('tests/cpp/discovery.py'), candidate])
test('Grimmory OPDS', python, args: [files('tests/cpp/grimmory.py'), candidate])
test('provider replay', python, args: ['-B', files('tests/cpp/providers.py'), candidate])
test('PDF fallback', python, args: ['-B', files('tests/cpp/pdf.py'), candidate])
test('corpus import', python, args: ['-B', files('tests/cpp/imports.py'), candidate], timeout: 180)
replace_tests = executable('replace-paper', 'tests/cpp/replace.cpp', 'src/app/import.cpp', 'src/app/corpus.cpp', 'src/app/pdf.cpp', 'src/app/policy.cpp',
  dependencies: [core_dep, dependency('threads'), dependency('sqlite3', version: '>=3.31'), dependency('libblake3'),
                 dependency('libcurl', version: '>=7.85'), dependency('tomlplusplus', version: '>=3.4', include_type: 'system'),
                 dependency('nlohmann_json', include_type: 'system')])
test('corpus replacement', python, args: ['-B', files('tests/cpp/replace.py'), candidate, replace_tests], timeout: 180)
test('paper fetch', python, args: ['-B', files('tests/cpp/fetch.py'), candidate], timeout: 90)
test('paper commands', python, args: ['-B', files('tests/cpp/papers.py'), candidate], timeout: 90)
test('library changes', python, args: ['-B', files('tests/cpp/writes.py'), candidate])
test('MCP stdio', python, args: ['-B', files('tests/cpp/mcp.py'), candidate])

if get_option('simeon_title')
  subdir('tools/simeon-title')
endif
