project('zpdf', 'c', version: 'e948e60', license: 'CC0-1.0')

zig = find_program('zig')
# zig has no --version option, so find_program cannot check it.
version = run_command(zig, 'version', check: true).stdout().strip()
assert(version.version_compare('>=0.15') and version.version_compare('<0.18'), 'Install Zig 0.15, 0.16 or 0.17')
target = []
system_libraries = []
if host_machine.system() == 'darwin'
  # Runs on any Mac of this type, not only on one like the build machine.
  target = ['-Dtarget=' + host_machine.cpu_family() + '-macos.14.0']
elif host_machine.system() == 'windows'
  target = ['-Dtarget=x86_64-windows-gnu']
  system_libraries = [meson.get_compiler('c').find_library('ntdll')]
endif
# Safe mode checks bounds and overflow. The input is untrusted.
library = custom_target('zpdf', output: 'libzpdf_capi.a',
  command: ['sh', files('build.sh'), meson.current_source_dir(), zig, '@PRIVATE_DIR@', '@OUTPUT@', target],
  # A new download is newer, so this rebuilds after the wrap changes.
  depend_files: files('build.zig', 'build.sh'))
zpdf_dep = declare_dependency(sources: library, link_with: library, dependencies: system_libraries)
