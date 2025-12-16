# Vosk STT GStreamer Plugin Build

# Include directories (RELATIVE ONLY)
vosk_inc = include_directories(
  'libs/vosk-linux-aarch64-0.3.45'
)

# Vosk library paths - Use absolute path from source directory
vosk_libs = []
vosk_dir = get_option('vosk_dir')

if vosk_dir == ''
  # Use aarch64 library with absolute path
  vosk_lib_path = meson.current_source_dir() / 'libs/vosk-linux-aarch64-0.3.45/libvosk.so'
  vosk_libs = [vosk_lib_path]
  message('Using Vosk library: ' + vosk_lib_path)
else
  vosk_libs = [vosk_dir + '/libvosk.so']
  message('Using specified Vosk library: ' + vosk_dir)
endif

# Declare dependency
vosk_dep = declare_dependency(
  include_directories: vosk_inc,
  dependencies: [math_dep, stdcpp_dep]
)

# Plugin source
vosk_sources = files('gstvoskstt.cpp')

# Build the plugin
shared_library(
  'gstvoskstt',
  vosk_sources,
  dependencies: [
    gst_dep,
    gst_base_dep,
    glib_dep,
    gobject_dep,
    vosk_dep,
    thread_dep,
    comm_dep
  ],
  link_args: vosk_libs,
  install: false,
  name_prefix: '',
  cpp_args: ['-DPACKAGE="voskstt"']
)

# Summary
message('Vosk STT plugin configured')
message('  Model default: ' + get_option('vosk_model_path'))