VERSION := 1.1.7
PRODUCT := T2TahoeFixup
LILU_VERSION := 1.7.2
HASHSTORE_TABLE_DIR ?= $(CURDIR)/wifi/T2WLANHashstore

MACKERNELSDK := $(CURDIR)/MacKernelSDK
LILU_RES := $(CURDIR)/Lilu.kext/Contents/Resources
SDKROOT := $(shell xcrun --show-sdk-path)

CC := xcrun clang
CXX := xcrun clang++
STRIP := xcrun strip
CLANG_RT_KEXT := $(shell xcrun clang++ -print-resource-dir)/lib/darwin/libclang_rt.cc_kext.a

COMMON_FLAGS := \
	-arch x86_64 \
	-mkernel \
	-mmacosx-version-min=11.0 \
	-nostdinc \
	-isystem $(MACKERNELSDK)/Headers \
	-isystem $(MACKERNELSDK)/Headers/libkern \
	-isystem $(LILU_RES) \
	-I$(CURDIR)/src \
	-DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-DPRODUCT_NAME=$(PRODUCT) \
	-DMODULE_VERSION=$(VERSION) \
	-DLILU_KEXTPATCH_SUPPORT=1 \
	-fno-builtin \
	-fno-common \
	-fstack-protector-strong \
	-Wall -Wextra -Werror=return-type

CFLAGS := $(COMMON_FLAGS) -std=c11
CXXFLAGS := $(COMMON_FLAGS) -std=c++17 -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics

LDFLAGS := \
	-arch x86_64 \
	-mkernel \
	-mmacosx-version-min=11.0 \
	-nostdlib \
	-Xlinker -kext \
	-Wl,-no_fixup_chains \
	-L$(MACKERNELSDK)/Library/x86_64 \
	-L$(SDKROOT)/usr/lib

LDLIBS := -lkmodc++ -lkmod $(CLANG_RT_KEXT)

CXX_SRCS := \
	src/t2_config.cpp \
	src/t2_acm.cpp \
	src/t2_identity.cpp \
	src/t2_manifest.cpp \
	src/t2_vfs.cpp \
	src/plugin_entry.cpp

C_SRCS := src/kmod_info.c
LILU_START_SRC := $(LILU_RES)/Library/plugin_start.cpp

BUILD_DIR := build

define BUILD_CONFIG
$(1)_FLAGS := $(2)
$(1)_OBJ_DIR := $(BUILD_DIR)/obj/$(1)
$(1)_KEXT := $(BUILD_DIR)/$(1)/$(PRODUCT).kext
$(1)_BIN := $$($(1)_KEXT)/Contents/MacOS/$(PRODUCT)
$(1)_PLIST := $$($(1)_KEXT)/Contents/Info.plist
$(1)_ZIP := $(BUILD_DIR)/$(PRODUCT)-$(VERSION)-$(1).zip

$(1)_OBJS := \
	$$(patsubst src/%.cpp,$$($(1)_OBJ_DIR)/%.o,$(CXX_SRCS)) \
	$$(patsubst src/%.c,$$($(1)_OBJ_DIR)/%.o,$(C_SRCS)) \
	$$($(1)_OBJ_DIR)/plugin_start.o

$$($(1)_OBJ_DIR)/%.o: src/%.cpp
	@mkdir -p $$(dir $$@)
	$(CXX) $(CXXFLAGS) $$($(1)_FLAGS) -c $$< -o $$@

$$($(1)_OBJ_DIR)/%.o: src/%.c
	@mkdir -p $$(dir $$@)
	$(CC) $(CFLAGS) $$($(1)_FLAGS) -c $$< -o $$@

$$($(1)_OBJ_DIR)/plugin_start.o: $(LILU_START_SRC)
	@mkdir -p $$(dir $$@)
	$(CXX) $(CXXFLAGS) $$($(1)_FLAGS) -c $$< -o $$@

$$($(1)_BIN): $$($(1)_OBJS)
	@mkdir -p $$(dir $$@)
	$(CXX) $(LDFLAGS) $$^ $(LDLIBS) -o $$@
	$(if $(filter Release,$(1)),$(STRIP) -x $$@,)

$$($(1)_PLIST): Info.plist
	@mkdir -p $$(dir $$@)
	cp $$< $$@

$$($(1)_ZIP): $$($(1)_BIN) $$($(1)_PLIST)
	@rm -f $$@
	cd $(BUILD_DIR)/$(1) && zip -rq ../$$(notdir $$@) $(PRODUCT).kext

.PHONY: $(1)
$(1): $$($(1)_ZIP)
endef

$(eval $(call BUILD_CONFIG,Release,-Os -DNDEBUG))
$(eval $(call BUILD_CONFIG,Debug,-O0 -g -DDEBUG=1))

.PHONY: all wifi test test-wifi deps clean
all: Release Debug wifi

WIFI_BUILD_DIR := $(BUILD_DIR)/wifi
WIFI_OBJ_DIR := $(BUILD_DIR)/obj/wifi
WIFI_INJECTOR_KEXT := $(WIFI_BUILD_DIR)/T2WLANInjector.kext
WIFI_INJECTOR_ZIP := $(BUILD_DIR)/T2WLANInjector-$(VERSION).zip
WIFI_HASHSTORE_KEXT := $(WIFI_BUILD_DIR)/T2WLANHashstore.kext
WIFI_HASHSTORE_BIN := $(WIFI_HASHSTORE_KEXT)/Contents/MacOS/T2WLANHashstore
WIFI_HASHSTORE_PLIST := $(WIFI_HASHSTORE_KEXT)/Contents/Info.plist
WIFI_HASHSTORE_ZIP := $(BUILD_DIR)/T2WLANHashstore-$(VERSION)-Release.zip

WIFI_COMMON_FLAGS := \
	-arch x86_64 \
	-mkernel \
	-mmacosx-version-min=11.0 \
	-nostdinc \
	-isystem $(MACKERNELSDK)/Headers \
	-isystem $(MACKERNELSDK)/Headers/libkern \
	-I$(HASHSTORE_TABLE_DIR) \
	-I$(CURDIR)/wifi/T2WLANHashstore \
	-DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT \
	-DMODULE_VERSION=$(VERSION) \
	-fno-builtin \
	-fno-common \
	-fstack-protector-strong \
	-Wall -Wextra -Werror=return-type

$(WIFI_OBJ_DIR)/T2WLANHashstore.o: wifi/T2WLANHashstore/T2WLANHashstore.cpp wifi/T2WLANHashstore/IOImageLoaderDatastore.hpp $(HASHSTORE_TABLE_DIR)/hashstore_table.inc
	@mkdir -p $(dir $@)
	$(CXX) $(WIFI_COMMON_FLAGS) -std=c++17 -fapple-kext -fno-exceptions -fno-rtti -fno-threadsafe-statics -Os -DNDEBUG -c $< -o $@

$(WIFI_OBJ_DIR)/kmod_info.o: wifi/T2WLANHashstore/kmod_info.c
	@mkdir -p $(dir $@)
	$(CC) $(WIFI_COMMON_FLAGS) -std=c11 -Os -DNDEBUG -c $< -o $@

$(WIFI_HASHSTORE_BIN): $(WIFI_OBJ_DIR)/T2WLANHashstore.o $(WIFI_OBJ_DIR)/kmod_info.o
	@mkdir -p $(dir $@)
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(WIFI_HASHSTORE_PLIST): wifi/T2WLANHashstore/Info.plist
	@mkdir -p $(dir $@)
	cp $< $@

$(WIFI_HASHSTORE_ZIP): $(WIFI_HASHSTORE_BIN) $(WIFI_HASHSTORE_PLIST)
	@rm -f $@
	cd $(WIFI_BUILD_DIR) && zip -rq ../$(notdir $@) T2WLANHashstore.kext

$(WIFI_INJECTOR_KEXT)/Contents/Info.plist: wifi/T2WLANInjector.kext/Contents/Info.plist
	@mkdir -p $(dir $@)
	cp $< $@

$(WIFI_INJECTOR_ZIP): $(WIFI_INJECTOR_KEXT)/Contents/Info.plist
	@rm -f $@
	cd $(WIFI_BUILD_DIR) && zip -rq ../$(notdir $@) T2WLANInjector.kext

wifi: $(WIFI_INJECTOR_ZIP) $(WIFI_HASHSTORE_ZIP)

test:
	@mkdir -p $(BUILD_DIR)/test
	$(CXX) -std=c++17 -O1 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I$(CURDIR)/src src/t2_manifest.cpp tests/test_manifest.cpp -o $(BUILD_DIR)/test/test_manifest
	$(BUILD_DIR)/test/test_manifest

test-wifi: wifi
	python3 wifi/scripts/verify_hashstore_abi.py \
		--hashstore-kext $(WIFI_HASHSTORE_KEXT) \
		--injector-kext $(WIFI_INJECTOR_KEXT) \
		$$(ls /Library/Developer/KDKs/*/System/Library/Extensions/IOImageLoader.kext/Contents/MacOS/IOImageLoader 2>/dev/null | tail -n 1 | sed 's/^/--ioimageloader-bin /')

deps:
	@if [ ! -d "$(MACKERNELSDK)" ]; then \
		git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git "$(MACKERNELSDK)"; \
	fi
	@if [ ! -d "$(CURDIR)/Lilu.kext" ]; then \
		tmpdir=$$(mktemp -d); \
		curl -fsSL -o "$$tmpdir/Lilu.zip" "https://github.com/acidanthera/Lilu/releases/download/$(LILU_VERSION)/Lilu-$(LILU_VERSION)-DEBUG.zip"; \
		unzip -q "$$tmpdir/Lilu.zip" 'Lilu.kext/*' -d "$$tmpdir"; \
		mv "$$tmpdir/Lilu.kext" "$(CURDIR)/Lilu.kext"; \
		rm -rf "$$tmpdir"; \
	fi

clean:
	rm -rf $(BUILD_DIR)
