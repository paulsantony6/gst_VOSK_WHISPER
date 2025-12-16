# Communication backend build file - FIXED

glib_dep = dependency('glib-2.0')

comm_backend = get_option('comm_backend')
mqtt_broker = get_option('mqtt_broker')
mqtt_port = get_option('mqtt_port')

# Source files based on backend selection
comm_sources = files('comm.h')
comm_deps = [glib_dep]
comm_args = []

if comm_backend == 'tcp'
  comm_sources += files('comm_tcp.cpp')
  comm_args += '-DCOMM_BACKEND_TCP'
  message('Building with TCP backend')
  
elif comm_backend == 'mqtt'
  comm_sources += files('comm_mqtt.cpp')
  comm_args += '-DCOMM_BACKEND_MQTT'
  # Pass MQTT config from meson_options.txt to C++ code
  comm_args += '-DMQTT_BROKER="' + mqtt_broker + '"'
  comm_args += '-DMQTT_PORT=' + mqtt_port.to_string()
  
  # Add mosquitto dependency
  mosquitto_dep = dependency('libmosquitto', required: false)
  if not mosquitto_dep.found()
    mosquitto_dep = meson.get_compiler('c').find_library('mosquitto', required: false)
    if not mosquitto_dep.found()
      error('MQTT backend requires libmosquitto')
    endif
  endif
  comm_deps += mosquitto_dep
  
  message('Building with MQTT backend: ' + mqtt_broker + ':' + mqtt_port.to_string())
  
elif comm_backend == 'printf'
  comm_sources += files('comm_printf.cpp')
  comm_args += '-DCOMM_BACKEND_PRINTF'
  message('Building with PRINTF backend (console output)')
endif

# Build communication backend as static library
libcomm = static_library('gstcomm',
  comm_sources,
  dependencies: comm_deps,
  cpp_args: comm_args,
  include_directories: include_directories('.')
)

# Declare dependency for other parts to use
comm_dep = declare_dependency(
  link_with: libcomm,
  include_directories: include_directories('.'),
  compile_args: comm_args,
  dependencies: comm_deps
)