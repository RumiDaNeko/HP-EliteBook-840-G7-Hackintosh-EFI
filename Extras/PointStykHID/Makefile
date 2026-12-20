NAME	:= PointStykHID
VERSION	:= 1.0.0
ROOT	:= $(CURDIR)
SDK	:= $(ROOT)/MacKernelSDK
LILU	:= $(ROOT)/LiluSDK/Lilu.kext/Contents/Resources
BUILD	:= $(ROOT)/build
KEXT	:= $(BUILD)/$(NAME).kext
BIN	:= $(KEXT)/Contents/MacOS/$(NAME)

CXXFLAGS := -arch x86_64 -std=c++17 -O2 -g -fapple-kext -fno-exceptions -fno-rtti \
	-fno-stack-protector -fno-builtin -fno-asynchronous-unwind-tables -mno-red-zone \
	-nostdinc -DKERNEL -DKERNEL_PRIVATE -D__APPLE__ -D__MACH__ \
	-I$(SDK)/Headers -I$(LILU) -I$(ROOT) \
	-mmacosx-version-min=10.6 -DAPPLE_KEXT_ASSERTIONS=1 -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-fno-common -fasm-blocks -mmmx -msse -msse2 -msse3 -mssse3 -mfpmath=sse \
	-ftree-vectorize -fno-non-call-exceptions \
	-Wall -Wextra -Werror -Wno-unused-parameter -Wno-deprecated-declarations \
	-Wno-vla -Wno-ossharedptr-misuse \
	-fdebug-compilation-dir=. \
	-ffile-prefix-map=$(ROOT)=/PointStykHID -ffile-prefix-map=$(SDK)=/MacKernelSDK \
	-ffile-prefix-map=$(LILU)=/Lilu \
	-DPRODUCT_NAME=$(NAME) -DMODULE_VERSION=$(VERSION)

SRCS := $(ROOT)/kern_start.cpp $(ROOT)/PointStykMouseDevice.cpp \
	$(LILU)/Library/plugin_start.cpp
OBJS := $(addprefix $(BUILD)/,$(notdir $(SRCS:.cpp=.o)))

all: $(KEXT)

$(BUILD):
	mkdir -p $@ $(KEXT)/Contents/MacOS

$(BUILD)/%.o: $(ROOT)/%.cpp | $(BUILD)
	xcrun clang++ $(CXXFLAGS) -c $< -o $@

$(BUILD)/plugin_start.o: $(LILU)/Library/plugin_start.cpp | $(BUILD)
	xcrun clang++ $(CXXFLAGS) -c $< -o $@

$(KEXT): $(OBJS)
	ZERO_AR_DATE=1 xcrun ld -arch x86_64 -kext -undefined dynamic_lookup -no_fixup_chains \
		-macos_version_min 10.6 -oso_prefix $(BUILD)/ -o $(BIN) $(OBJS) \
		$(SDK)/Library/x86_64/libkmod.a
	xcrun strip -S $(BIN)
	cp $(ROOT)/Info.plist $(KEXT)/Contents/Info.plist
	@echo "built $(KEXT)"

clean:
	rm -rf $(BUILD)

.PHONY: all clean
