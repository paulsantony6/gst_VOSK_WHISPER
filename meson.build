project('gst-stt-plugins', 'c', 'cpp',
  version: '1.0.0',
  default_options: ['cpp_std=c++11', 'c_std=c11', 'warning_level=1']
)

cc = meson.get_compiler('c')
cpp = meson.get_compiler('cpp')

# GStreamer dependencies
gst_dep = dependency('gstreamer-1.0', version: '>=1.0', required: true)
gst_base_dep = dependency('gstreamer-base-1.0', version: '>=1.0', required: true)
glib_dep = dependency('glib-2.0', required: true)
gobject_dep = dependency('gobject-2.0', required: true)

# Common dependencies
thread_dep = dependency('threads')
math_dep = cc.find_library('m', required: false)
stdcpp_dep = cpp.find_library('stdc++', required: false)

# Build common communication library
subdir('com')

# Build plugins
subdir('mach/vosk')
subdir('mach/whisper')

# Summary
summary({
  'Communication Backend': get_option('comm_backend'),
  'Vosk Model Default': get_option('vosk_model_path'),
  'Whisper Model Default': get_option('whisper_model_path'),
}, section: 'Configuration')

summary({
  'voskstt plugin': true,
  'whisperstt plugin': true,
}, section: 'Plugins Built', bool_yn: true)
