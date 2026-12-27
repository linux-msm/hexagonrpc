project('fastrpc', 'c', version: '0.5.0', meson_version: '>=1.1')

version_array = meson.project_version().split('.')
api_version = version_array[0] + '.' + version_array[1]

include = include_directories('include')
client_target = get_option('libexecdir') / 'hexagonrpc'
hexagonrpcd_root_dir = get_option('hexagonrpcd_root_dir')

cflags = ['-Wall', '-Wextra', '-Wpedantic', '-Wno-unused-parameter', '-DHEXAGONRPC_ROOT_DIR="' + hexagonrpcd_root_dir + '"']

if get_option('hexagonrpcd_verbose')
  cflags += '-DHEXAGONRPC_VERBOSE'
endif

subdir('libhexagonrpc')
subdir('hexagonrpcd')
subdir('chrecd')

subdir('data')
subdir('tools')

subdir('tests')
