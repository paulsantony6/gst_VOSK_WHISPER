#!/bin/bash
# Cross-compile whisper-unified with ALSA support for ARM64

set -e

# Check environment
if [ -z "$CC" ] || [ -z "$CXX" ] || [ -z "$SDKTARGETSYSROOT" ]; then
    echo "ERROR: Yocto SDK environment not set!"
    echo "Run: source /opt/poky/4.0.17/environment-setup-cortexa73-poky-linux"
    exit 1
fi

echo "=== Yocto SDK Environment ==="
echo "CC: $CC"
echo "CXX: $CXX"
echo "SYSROOT: $SDKTARGETSYSROOT"
echo ""

# Navigate to whisper.cpp directory
cd ~/Documents/Projects/STT_ASTRA/gst_whisper/whisper.cpp

# Build whisper.cpp library
echo "=== Building whisper.cpp library ==="
rm -rf build

cmake -B build \
  -DCMAKE_SYSTEM_NAME=Linux \
  -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_C_COMPILER=$CC \
  -DCMAKE_CXX_COMPILER=$CXX \
  -DCMAKE_FIND_ROOT_PATH=$SDKTARGETSYSROOT \
  -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER \
  -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY \
  -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY \
  -DGGML_NATIVE=OFF \
  -DBUILD_SHARED_LIBS=OFF

cmake --build build --config Release -j$(nproc)

# Copy ALSA header to examples directory
echo ""
echo "=== Setting up ALSA-based files ==="
cd examples

# Check if common-alsa.h was created
if [ ! -f common-alsa.h ]; then
    echo "ERROR: common-alsa.h not found!"
    echo "Please save the common-alsa.h artifact to this directory first."
    exit 1
fi

# Check if whisper-unified-alsa.cpp exists
if [ ! -f whisper-unified-alsa.cpp ]; then
    echo "ERROR: whisper-unified-alsa.cpp not found!"
    echo "Please save the whisper-unified-alsa.cpp artifact to this directory first."
    exit 1
fi

# Compile whisper-unified with ALSA
echo ""
echo "=== Compiling whisper-unified-alsa ==="

$CXX -O3 -std=c++11 \
  -I../include -I. \
  whisper-unified-alsa.cpp \
  ../build/src/libwhisper.a \
  ../build/ggml/src/libggml-base.a \
  ../build/ggml/src/ggml-cpu/libggml-cpu.a \
  -lasound \
  -lpthread -lm -lstdc++ \
  -o whisper-unified-alsa

if [ $? -eq 0 ]; then
    echo ""
    echo "=== SUCCESS! ==="
    echo "Binary created: $(pwd)/whisper-unified-alsa"
    echo ""
    echo "File info:"
    file whisper-unified-alsa
    ls -lh whisper-unified-alsa
    echo ""
    echo "To test on device:"
    echo "  1. Copy binary and model to device"
    echo "  2. Run: ./whisper-unified-alsa -m /path/to/model.bin"
    echo "  3. For file mode: ./whisper-unified-alsa -m model.bin -f audio.wav"
else
    echo ""
    echo "=== COMPILATION FAILED ==="
    exit 1
fi