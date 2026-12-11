project('phonemic', 'c',
  version: '0.1.2',
  default_options: [
    'c_std=c11',
    'warning_level=2',
  ],
)

gnome = import('gnome')
cc = meson.get_compiler('c')

gtk4_dep = dependency('gtk4', version: '>= 4.10')
pipewire_dep = dependency('libpipewire-0.3')
openssl_dep = dependency('openssl')
qrencode_dep = dependency('libqrencode')
dbusmenu_dep = dependency('dbusmenu-glib-0.4')
math_dep = cc.find_library('m', required: false)
threads_dep = dependency('threads')

blueprint_compiler = find_program('blueprint-compiler')

blueprints = custom_target('blueprints',
  input: files('data/ui/window.blp'),
  output: 'window.ui',
  command: [blueprint_compiler, 'compile', '--output', '@OUTPUT@', '@INPUT@'],
)

# Copy window.ui under data/ui/ inside builddir so gresource resolves ui/window.ui
ui_dir_copy = custom_target('ui-copy',
  input: blueprints,
  output: 'phonemic_ui_stamp',
  command: ['sh', '-c', 'mkdir -p ui && cp "$1" ui/window.ui && touch "$2"', '_', '@INPUT@', '@OUTPUT@'],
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
  sources + [resources],
  dependencies: [
    gtk4_dep,
    pipewire_dep,
    openssl_dep,
    qrencode_dep,
    dbusmenu_dep,
    math_dep,
    threads_dep,
  ],
  install: true,
)

test_exe = executable('test_core',
  files('tests/test_core.c', 'src/audio_engine.c', 'src/net_server.c') + [resources],
  include_directories: include_directories('src'),
  dependencies: [
    gtk4_dep,
    pipewire_dep,
    openssl_dep,
    math_dep,
    threads_dep,
  ],
)

test('phonemic-core', test_exe)
