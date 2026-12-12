project('phonemic', 'c',
  version: '0.1.4',
  default_options: [
    'c_std=c11',
    'warning_level=2',
  ],
)

gnome = import('gnome')
cc = meson.get_compiler('c')
is_windows = host_machine.system() == 'windows'

gtk4_dep = dependency('gtk4', version: '>= 4.10')
openssl_dep = dependency('openssl')
qrencode_dep = dependency('libqrencode')
math_dep = cc.find_library('m', required: false)
threads_dep = dependency('threads')

common_deps = [
  gtk4_dep,
  openssl_dep,
  math_dep,
  threads_dep,
]

app_deps = common_deps + [qrencode_dep]
test_deps = common_deps

extra_sources = []

if is_windows
  windows = import('windows')
  extra_sources += windows.compile_resources('data/phonemic.rc')
  win_sys_deps = [
    cc.find_library('ws2_32'),
    cc.find_library('iphlpapi'),
    cc.find_library('ole32'),
    cc.find_library('avrt'),
    cc.find_library('shell32'),
    cc.find_library('user32'),
    cc.find_library('gdi32'),
    cc.find_library('uuid'),
  ]
  app_deps += win_sys_deps
  test_deps += win_sys_deps
else
  pipewire_dep = dependency('libpipewire-0.3')
  dbusmenu_dep = dependency('dbusmenu-glib-0.4')
  app_deps += [pipewire_dep, dbusmenu_dep]
  test_deps += [pipewire_dep]
endif

blueprint_compiler = find_program('blueprint-compiler')
python_prog = find_program('python3', 'python')

blueprints = custom_target('blueprints',
  input: files('data/ui/window.blp'),
  output: 'window.ui',
  command: [blueprint_compiler, 'compile', '--output', '@OUTPUT@', '@INPUT@'],
)

# Copy window.ui under ui/ inside builddir so gresource resolves ui/window.ui
ui_dir_copy = custom_target('ui-copy',
  input: blueprints,
  output: 'phonemic_ui_stamp',
  command: [
    python_prog, '-c',
    'import os, shutil, pathlib, sys; os.makedirs("ui", exist_ok=True); shutil.copyfile(sys.argv[1], "ui/window.ui"); pathlib.Path(sys.argv[2]).touch()',
    '@INPUT@', '@OUTPUT@',
  ],
)

resources = gnome.compile_resources('phonemic-resources',
  'data/phonemic.gresource.xml',
  source_dir: ['data', meson.current_build_dir()],
  dependencies: [ui_dir_copy],
)

sources = files(
  'src/main.c',
  'src/app_window.c',
  'src/audio_engine.c',
  'src/net_server.c',
  'src/qr_util.c',
  'src/tray_icon.c',
)

executable('phonemic',
  sources + extra_sources + [resources],
  dependencies: app_deps,
  win_subsystem: 'windows',
  install: true,
)

test_exe = executable('test_core',
  files('tests/test_core.c', 'src/audio_engine.c', 'src/net_server.c') + [resources],
  include_directories: include_directories('src'),
  dependencies: test_deps,
)

test('phonemic-core', test_exe)
