valgrind = find_program('valgrind', required : false)

if valgrind.found()
  add_test_setup('valgrind', exe_wrapper : valgrind)
endif

test_iobuffer = executable('test_iobuffer',
  'test_iobuffer.c',
  '../hexagonrpcd/iobuffer.c',
  c_args : cflags,
  include_directories : include,
)

sample_file = custom_target('sample_file',
  input : 'sample_file.txt',
  output : 'sample_file.txt',
  command : ['cp', '@INPUT@', '@OUTPUT@']
)
test_hexagonfs = executable('test_hexagonfs',
  'test_hexagonfs.c',
  '../hexagonrpcd/hexagonfs.c',
  '../hexagonrpcd/hexagonfs_mapped.c',
  c_args : cflags,
  include_directories : include,
)

test_overlay = executable('test_overlay',
  'test_overlay.c',
  '../hexagonrpcd/hexagonfs.c',
  '../hexagonrpcd/hexagonfs_mapped.c',
  '../hexagonrpcd/hexagonfs_virt_dir.c',
  '../hexagonrpcd/rpcd_builder.c',
  c_args : cflags,
  include_directories : include,
)

test_rpcd_builder = executable('test_rpcd_builder',
  'test_rpcd_builder.c',
  '../hexagonrpcd/hexagonfs.c',
  '../hexagonrpcd/hexagonfs_mapped.c',
  '../hexagonrpcd/hexagonfs_virt_dir.c',
  '../hexagonrpcd/rpcd_builder.c',
  c_args : cflags,
  include_directories : include,
)

test_apps_std = executable('test_apps_std',
  'test_apps_std.c',
  '../hexagonrpcd/apps_std.c',
  '../hexagonrpcd/hexagonfs.c',
  '../hexagonrpcd/hexagonfs_mapped.c',
  '../hexagonrpcd/hexagonfs_virt_dir.c',
  '../hexagonrpcd/interface/apps_std.c',
  '../hexagonrpcd/rpcd_builder.c',
  c_args : cflags,
  include_directories : include,
)

test_hexagonrpc = executable('test_hexagonrpc',
  'test_hexagonrpc.c',
  '../libhexagonrpc/hexagonrpc.c',
  c_args : cflags,
  include_directories : include,
)

test('iobuffer', test_iobuffer)
test('hexagonfs', test_hexagonfs, args : [sample_file])
test('overlay', test_overlay)
test('rpcd_builder', test_rpcd_builder)
test('apps_std', test_apps_std)
test('hexagonrpc', test_hexagonrpc)
