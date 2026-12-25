# Copyright 2021-2026 David Robillard <d@drobilla.net>
# SPDX-License-Identifier: 0BSD OR ISC

# Suppress some additional C warnings in tests
test_c_args = []
if get_option('warning_level') == 'everything'
  if cc.get_id() == 'clang'
    test_c_args += [
      '-Wno-float-equal',
      '-Wno-switch-enum',
    ]
  elif cc.get_id() == 'gcc'
    test_c_args += [
      '-Wno-float-equal',
      '-Wno-strict-overflow',
      '-Wno-switch-enum',
    ]
  elif cc.get_id() == 'msvc'
    test_c_args += [
      '/wd4061',  # enumerator in switch is not explicitly handled
    ]
  endif

  test_c_args = cc.get_supported_arguments(test_c_args)
endif

test_c_args += c_suppressions

# Check licensing metadata
if not meson.is_subproject() and get_option('lint')
  reuse = find_program('reuse', required: false)
  if reuse.found()
    test('REUSE', reuse, args: ['--root', pugl_src_root, 'lint'], suite: 'data')
  endif
endif

basic_exclusive_tests = []

basic_tests = [
  'bad_call',
  'pointer',
  'cursor',
  'realize',
  'redisplay',
  'scale_factor',
  'show_hide',
  'size',
  'strerror',
  'stub',
  'stub_hints',
  'text_input',
  'update',
  'view',
  'world',
]

cairo_tests = ['cairo']

gl_tests = ['gl', 'gl_free_unrealized', 'gl_hints']

vulkan_tests = ['vulkan']

if platform != 'x11' or use_xsync
  basic_exclusive_tests += ['local_copy_paste', 'remote_copy_paste']
  basic_tests += ['timer']
endif

# Basic tests that only need a stub backend
foreach test : basic_tests
  test(
    test,
    executable(
      'test_' + test,
      'test_@0@.c'.format(test),
      c_args: test_c_args,
      dependencies: [m_dep, pugl_dep, pugl_stub_dep, puglutil_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )
endforeach

# Basic tests that only need a stub backend and must be run sequentially
foreach test : basic_exclusive_tests
  test(
    test,
    executable(
      'test_' + test,
      'test_@0@.c'.format(test),
      c_args: test_c_args,
      dependencies: [pugl_dep, pugl_stub_dep, puglutil_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )
endforeach

# X11 clipboard regression that requires a fresh selection owner state
if platform == 'x11'
  test(
    'x11_empty_clipboard',
    executable(
      'test_x11_empty_clipboard',
      'test_x11_empty_clipboard.c',
      c_args: test_c_args,
      dependencies: [pugl_dep, pugl_stub_dep, puglutil_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )

  # This changes the keyboard map for a moment
  test(
    'x11_key_character',
    executable(
      'test_x11_key_character',
      'test_x11_key_character.c',
      c_args: test_c_args,
      dependencies: [pugl_dep, pugl_stub_dep, puglutil_dep, x11_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )
endif

# KMS keyboard and mouse input from virtual devices (skipped without uinput)
if platform == 'kms'
  test(
    'kms_input',
    executable(
      'test_kms_input',
      'test_kms_input.c',
      c_args: test_c_args + [
        '-DPUGL_TEST_KMS_KEYBOARD=@0@'.format(kms_keyboard ? 1 : 0),
      ],
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )

  test(
    'kms_headless',
    executable(
      'test_kms_headless',
      'test_kms_headless.c',
      c_args: test_c_args,
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )
endif

# MacOS native drag-and-drop destination regression
if platform == 'mac'
  test(
    'mac_drag_drop',
    executable(
      'test_mac_drag_drop',
      'test_mac_drag_drop.m',
      objc_args: objc_suppressions,
      dependencies: [m_dep, pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )

  test(
    'mac_embedded',
    executable(
      'test_mac_embedded',
      'test_mac_embedded.m',
      objc_args: objc_suppressions,
      dependencies: [m_dep, pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )

  test(
    'mac_window_lifecycle',
    executable(
      'test_mac_window_lifecycle',
      'test_mac_window_lifecycle.m',
      objc_args: objc_suppressions,
      dependencies: [m_dep, pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )

  test(
    'mac_full_screen',
    executable(
      'test_mac_full_screen',
      'test_mac_full_screen.m',
      objc_args: objc_suppressions,
      dependencies: [m_dep, pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )

  test(
    'mac_size_limits',
    executable(
      'test_mac_size_limits',
      'test_mac_size_limits.m',
      objc_args: objc_suppressions,
      dependencies: [m_dep, pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )

  test(
    'mac_retired_view_events',
    executable(
      'test_mac_retired_view_events',
      'test_mac_retired_view_events.m',
      objc_args: objc_suppressions,
      dependencies: [m_dep, pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )

  test(
    'mac_keyboard',
    executable(
      'test_mac_keyboard',
      'test_mac_keyboard.m',
      objc_args: objc_suppressions,
      dependencies: [m_dep, pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )
endif

# Win32 native drag-and-drop regression
if platform == 'win'
  test(
    'win_drop',
    executable(
      'test_win_drop',
      'test_win_drop.c',
      c_args: test_c_args + platform_args,
      dependencies: [pugl_dep, pugl_stub_dep, shlwapi_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )
endif

# Win32 regression for windows destroyed by their host
if platform == 'win'
  test(
    'win_host_destroy',
    executable(
      'test_win_host_destroy',
      'test_win_host_destroy.c',
      c_args: test_c_args + platform_args,
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )
endif

# Win32 regression for size limits that counted the frame of the window
if platform == 'win'
  test(
    'win_size_limits',
    executable(
      'test_win_size_limits',
      'test_win_size_limits.c',
      c_args: test_c_args + platform_args,
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )
endif

# Win32 test of the first frame of a window
if platform == 'win'
  test(
    'win_initial_frame',
    executable(
      'test_win_initial_frame',
      'test_win_initial_frame.c',
      c_args: test_c_args + platform_args,
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )
endif

# Win32 test of the scale factor of a program without a manifest
if platform == 'win'
  test(
    'win_scale_factor',
    executable(
      'test_win_scale_factor',
      'test_win_scale_factor.c',
      c_args: test_c_args + platform_args,
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )
endif

# Win32 regression for characters that arrive as a surrogate pair
if platform == 'win'
  test(
    'win_text',
    executable(
      'test_win_text',
      'test_win_text.c',
      c_args: test_c_args + platform_args,
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )
endif

# Characters that the keys write on several Win32 keyboard layouts
if platform == 'win'
  test(
    'win_key_character',
    executable(
      'test_win_key_character',
      'test_win_key_character.c',
      c_args: test_c_args + platform_args,
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )
endif

# Win32 regression for formats left by the previous application
if platform == 'win'
  test(
    'win_clipboard',
    executable(
      'test_win_clipboard',
      'test_win_clipboard.c',
      c_args: test_c_args + platform_args,
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )

  test(
    'win_clipboard_limit',
    executable(
      'test_win_clipboard_limit',
      'test_win_clipboard_limit.c',
      c_args: test_c_args + platform_args,
      dependencies: [pugl_dep, pugl_stub_dep],
      implicit_include_directories: false,
    ),
    is_parallel: false,
    suite: 'unit',
  )
endif

# Tests that need an OpenGL backend (on KMS, a display: see gl_suites)
gl_suites = platform == 'kms' ? ['unit', 'display'] : 'unit'
if opengl_dep.found()
  foreach test : gl_tests
    test(
      test,
      executable(
        'test_' + test,
        'test_@0@.c'.format(test),
        c_args: test_c_args + opengl_args,
        dependencies: [pugl_dep, pugl_gl_dep, puglutil_dep],
        implicit_include_directories: false,
      ),
      suite: gl_suites,
    )
  endforeach
endif

# Win32 regression for windows left alive by the OpenGL backend
if platform == 'win' and opengl_dep.found()
  test(
    'win_gl_close',
    executable(
      'test_win_gl_close',
      'test_win_gl_close.c',
      c_args: test_c_args + opengl_args + platform_args,
      dependencies: [pugl_dep, pugl_gl_dep],
      implicit_include_directories: false,
    ),
    suite: 'unit',
  )
endif

# Tests that need a Cairo backend
if cairo_dep.found()
  foreach test : cairo_tests
    test(
      test,
      executable(
        'test_' + test,
        'test_@0@.c'.format(test),
        c_args: test_c_args,
        dependencies: [pugl_dep, pugl_cairo_dep, puglutil_dep],
        implicit_include_directories: false,
      ),
      suite: 'unit',
    )
  endforeach
endif

# Tests that need a Vulkan backend
if vulkan_dep.found()
  foreach test : vulkan_tests
    test(
      test,
      executable(
        'test_' + test,
        'test_@0@.c'.format(test),
        c_args: test_c_args,
        dependencies: [pugl_dep, pugl_vulkan_dep, puglutil_dep],
        implicit_include_directories: false,
      ),
      suite: 'unit',
    )
  endforeach
endif

###################
# Header Warnings #
###################

subdir('headers')

########################
# WebAssembly Harness  #
########################

if platform == 'emscripten'
  subdir('wasm')
endif
