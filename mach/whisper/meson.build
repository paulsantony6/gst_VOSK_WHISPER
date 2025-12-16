# Include directories (RELATIVE ONLY)
whisper_inc = include_directories(
  'whisper.cpp/include',
  'whisper.cpp/examples',
  'whisper.cpp/ggml/include'
)

whisper_libs = [
  '../mach/whisper/whisper.cpp/build/src/libwhisper.a',
  '../mach/whisper/whisper.cpp/build/ggml/src/libggml.a',
  '../mach/whisper/whisper.cpp/build/ggml/src/libggml-cpu.a',
  '../mach/whisper/whisper.cpp/build/ggml/src/libggml-base.a',
  '../mach/whisper/whisper.cpp/build/examples/libcommon.a'
]

whisper_dep = declare_dependency(
  include_directories: whisper_inc,
  dependencies: [math_dep, stdcpp_dep]
)

whisper_sources = files('gstwhisperstt.cpp')

shared_library(
  'gstwhisperstt',
  whisper_sources,
  dependencies: [
    gst_dep, gst_base_dep, glib_dep, gobject_dep,
    whisper_dep, thread_dep, comm_dep
  ],
  link_args: ['-Wl,--start-group'] + whisper_libs + ['-Wl,--end-group'],
  install: false,
  name_prefix: '',
  cpp_args: ['-DPACKAGE="whisperstt"']
)