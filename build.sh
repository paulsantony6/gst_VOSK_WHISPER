#!/bin/bash
# Build script for GStreamer STT plugins

set -e

cd "$(dirname "$0")"

echo "========================================"
echo "GStreamer STT Plugins Build Script"
echo "========================================"

# Check if Yocto SDK is sourced
if [ -z "$CC" ] || [ -z "$CXX" ]; then
    echo "ERROR: Yocto SDK not sourced!"
    echo "Run: source /opt/poky/4.0.17/environment-setup-cortexa73-poky-linux"
    exit 1
fi

# Default options
COMM_BACKEND="tcp"
BUILD_DIR="build"
CLEAN=0
MQTT_BROKER="localhost"
MQTT_PORT="1883"

# Parse arguments
while [[ $# -gt 0 ]]; do
    case $1 in
        --comm)
            COMM_BACKEND="$2"
            shift 2
            ;;
        --mqtt-broker)
            MQTT_BROKER="$2"
            shift 2
            ;;
        --mqtt-port)
            MQTT_PORT="$2"
            shift 2
            ;;
        --clean)
            CLEAN=1
            shift
            ;;
        --help)
            echo "Usage: $0 [options]"
            echo ""
            echo "Options:"
            echo "  --comm BACKEND       Communication backend: tcp, mqtt, printf (default: tcp)"
            echo "  --mqtt-broker IP     MQTT broker address (default: localhost)"
            echo "  --mqtt-port PORT     MQTT broker port (default: 1883)"
            echo "  --clean              Clean build directory"
            echo "  --help               Show this help"
            echo ""
            echo "Examples:"
            echo "  $0                                    # Build with TCP (default)"
            echo "  $0 --comm mqtt                        # Build with MQTT (localhost:1883)"
            echo "  $0 --comm mqtt --mqtt-broker 192.168.1.100 --mqtt-port 1883"
            echo "  $0 --comm printf                      # Build with Printf (console)"
            echo "  $0 --clean                            # Clean build"
            exit 0
            ;;
        *)
            echo "Unknown option: $1"
            exit 1
            ;;
    esac
done

# Clean if requested
if [ $CLEAN -eq 1 ]; then
    echo "Cleaning build directory..."
    rm -rf $BUILD_DIR
    echo "Done!"
    exit 0
fi

echo "Configuration:"
echo "  Communication: $COMM_BACKEND"
if [ "$COMM_BACKEND" = "mqtt" ]; then
    echo "  MQTT Broker: $MQTT_BROKER"
    echo "  MQTT Port: $MQTT_PORT"
fi
echo "  SDK: $(basename $SDKTARGETSYSROOT)"
echo ""

# Check if whisper.cpp is built
WHISPER_LIB="mach/whisper/whisper.cpp/build/src/libwhisper.a"
if [ ! -f "$WHISPER_LIB" ]; then
    echo "ERROR: Whisper libraries not found!"
    echo ""
    echo "Build whisper.cpp first:"
    echo "  cd mach/whisper/whisper.cpp"
    echo "  rm -rf build"
    echo "  CC=$CC CXX=$CXX CFLAGS=\"-fPIC\" CXXFLAGS=\"-fPIC\" \\"
    echo "  cmake -B build -DCMAKE_C_FLAGS=\"-fPIC\" -DCMAKE_CXX_FLAGS=\"-fPIC\" \\"
    echo "        -DGGML_NATIVE=OFF -DBUILD_SHARED_LIBS=OFF"
    echo "  cmake --build build -j\$(nproc)"
    exit 1
fi

# Setup meson options
MESON_OPTS="-Dcomm_backend=$COMM_BACKEND"
if [ "$COMM_BACKEND" = "mqtt" ]; then
    MESON_OPTS="$MESON_OPTS -Dmqtt_broker=$MQTT_BROKER -Dmqtt_port=$MQTT_PORT"
fi

# Configure
echo "[1/2] Configuring build..."
meson setup $BUILD_DIR --cross-file cross-arm64.txt $MESON_OPTS --wipe 2>/dev/null || \
meson setup $BUILD_DIR --cross-file cross-arm64.txt $MESON_OPTS

# Build
echo "[2/2] Building plugins..."
meson compile -C $BUILD_DIR

# Show results
echo ""
echo "========================================"
echo "Build Complete!"
echo "========================================"
echo ""
echo "Plugins built:"
ls -lh $BUILD_DIR/mach/vosk/*.so 2>/dev/null || true
ls -lh $BUILD_DIR/mach/whisper/*.so 2>/dev/null || true
echo ""
echo "Communication backend: $COMM_BACKEND"
if [ "$COMM_BACKEND" = "mqtt" ]; then
    echo "MQTT Configuration:"
    echo "  Broker: $MQTT_BROKER"
    echo "  Port: $MQTT_PORT"
    echo "  Topics: gstreamer/stt/voskstt, gstreamer/stt/whisperstt"
fi
echo ""
echo " manually:"
echo "  adb push $BUILD_DIR/mach/vosk/gstvoskstt.so /home/root/audio/gstreamer/gst_1/"
echo "  adb push $BUILD_DIR/mach/whisper/gstwhisperstt.so /home/root/audio/gstreamer/gst_1/"
echo ""
echo "Test on device:"
echo "  adb shell"
echo
echo "  gst-inspect-1.0 voskstt"
echo "  gst-inspect-1.0 whisperstt"
