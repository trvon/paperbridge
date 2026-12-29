# Independent local build; no downloads, installation, or Paperbridge linkage.
target = meson.project_source_root() / 'target'
simeon = meson.get_compiler('cpp').find_library('simeon', dirs: target / 'simeon-build', static: true)
executable('simeon-title', 'main.cpp',
  include_directories: include_directories('../../target/simeon/include', is_system: true),
  dependencies: [simeon, dependency('nlohmann_json', include_type: 'system')])
