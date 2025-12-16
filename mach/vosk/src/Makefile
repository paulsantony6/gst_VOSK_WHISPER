.PHONY: all clean sp2txt build install

TARGET1 = sp2txt

C_FLAGS += -Wall -g -c -Werror -O2 -std=c++17 -p

CPP_FLAGS += -I../inc \
		-I../libs/onnx_linux/include

LIBS += -L../libs/onnx_linux/lib -Wl,-rpath,'$$ORIGIN/../libs/onnx_linux/lib' -lonnxruntime \
		-lasound \
		-lpthread

CROSS_CXX=g++

COMPILE.c = $(CROSS_CXX) $(C_FLAGS) $(CPP_FLAGS)
LINK.c = $(CROSS_CXX)

RELTARGET1 = ../bin/$(TARGET1)

RELOBJFILES1 = alsa_capture.o JsonEventServer.o

all: clean build

build: $(RELTARGET1)

$(RELTARGET1): $(RELOBJFILES1)
	$(LINK.c) -o $@ $^ $(LIBS)

install: $(RELTARGET1)
	mkdir -p $(REAX_RFS_DIR)/usr/bin
	install $(RELTARGET1) $(REAX_RFS_DIR)/usr/bin

$(RELOBJFILES1): %.o: %.cpp
	$(COMPILE.c) $< -o $@

clean:
	rm -rf ../bin/*
	rm -rf *.o
