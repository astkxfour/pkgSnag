PS5_HOST ?= ps5
PS5_PORT ?= 9021

ELF := pkgSnag.elf
# The version lives in the VERSION file. It is shown on the page, in the
# notification when pkgSnag starts, and in the release file's name.
VERSION := $(shell cat VERSION)

# "make host" builds a native test binary and doesn't need the SDK
ifeq ($(filter host clean,$(MAKECMDGOALS)),)
ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined - install https://github.com/ps5-payload-dev/sdk)
endif
endif

HOST_CC ?= cc

# mbedTLS (bundled source, built for each target)
MBED_DIR  := third_party/mbedtls
MBED_SRCS := $(wildcard $(MBED_DIR)/library/*.c)
TLS_FLAGS := -I$(MBED_DIR)/include -I. -DMBEDTLS_USER_CONFIG_FILE='"tls_config.h"'
MBED_CFLAGS := -O2 $(TLS_FLAGS) -I$(MBED_DIR)/library
PS5_MBED_OBJS  := $(patsubst $(MBED_DIR)/library/%.c,build/ps5/mbedtls/%.o,$(MBED_SRCS))
HOST_MBED_OBJS := $(patsubst $(MBED_DIR)/library/%.c,build/host/mbedtls/%.o,$(MBED_SRCS))

GEN := build/ui_html.h build/icon0_png.h build/cacert_pem.h
APP_CFLAGS := -Wall -O2 $(TLS_FLAGS) -Ibuild -Ithird_party/cjson \
              -DAPP_VERSION='"$(VERSION)"'
APP_SRCS := main.c dl.c store.c util.c icon.c net.c grab.c
APP_HDRS := app.h dl.h store.h net.h grab.h

all: $(ELF)

# cJSON (settings and lists), built on its own without the warnings
build/ps5/cJSON.o: third_party/cjson/cJSON.c
	@mkdir -p $(@D)
	$(CC) -O2 -w -c $< -o $@

build/host/cJSON.o: third_party/cjson/cJSON.c
	@mkdir -p $(@D)
	$(HOST_CC) -O2 -w -c $< -o $@

# the page, with its version filled in
build/ui_html.h: ui.html VERSION
	@mkdir -p build
	sed 's/@VERSION@/$(VERSION)/g' ui.html > build/ui.html
	cd build && xxd -i ui.html > ui_html.h

# the home screen icon (512x512 PNG), also the page's logo. An icon copied
# in from elsewhere can keep an older date than the last build, so the
# contents are compared too.
ifneq ($(shell cmp -s assets/icon.png build/icon0.png && echo same),same)
.PHONY: build/icon0_png.h
endif
build/icon0_png.h: assets/icon.png
	@mkdir -p build
	cp assets/icon.png build/icon0.png
	cd build && xxd -i icon0.png > icon0_png.h

build/cacert_pem.h: third_party/cacert.pem
	@mkdir -p build
	{ cat third_party/cacert.pem; printf '\0'; } > build/cacert_pem
	cd build && xxd -i cacert_pem > cacert_pem.h

build/ps5/mbedtls/%.o: $(MBED_DIR)/library/%.c tls_config.h
	@mkdir -p $(@D)
	$(CC) $(MBED_CFLAGS) -c $< -o $@

build/host/mbedtls/%.o: $(MBED_DIR)/library/%.c tls_config.h
	@mkdir -p $(@D)
	$(HOST_CC) $(MBED_CFLAGS) -c $< -o $@

$(ELF): $(APP_SRCS) $(APP_HDRS) $(GEN) VERSION $(PS5_MBED_OBJS) build/ps5/cJSON.o
	$(CC) $(APP_CFLAGS) -DPS5 -o $@ $(APP_SRCS) build/ps5/cJSON.o $(PS5_MBED_OBJS) \
		-lSceSystemService -lSceUserService -lkernel -lpthread

# A copy named with the version, for handing out: dist/pkgSnag-1.0.0.elf
dist: $(ELF)
	@mkdir -p dist
	cp $(ELF) dist/pkgSnag-$(VERSION).elf
	@echo "dist/pkgSnag-$(VERSION).elf"

# Native build for trying it on a Mac/PC. Everything goes under ./test-data
# (run it from the folder that should hold that).
host: $(APP_SRCS) $(APP_HDRS) $(GEN) VERSION $(HOST_MBED_OBJS) build/host/cJSON.o
	$(HOST_CC) $(APP_CFLAGS) -DFS_ROOT='"./test-data"' \
		-DDATA_DIR='"./test-data/data/snag"' \
		-DDEFAULT_SAVE_DIR='"./test-data/data/snag/downloads"' \
		-DAPPS_DIR='"./test-data/user/app"' \
		-o pkgSnag_host $(APP_SRCS) build/host/cJSON.o $(HOST_MBED_OBJS) -lpthread

clean:
	rm -rf build $(ELF) pkgSnag_host

# Send the payload to the PS5's ELF loader
test: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $^

.PHONY: all dist host clean test
