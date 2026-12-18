# Payloader BY_ChrisNWO — offline payload manager for PS5 (black & gold)
#
#   export PS5_PAYLOAD_SDK=/path/to/ps5-payload-dev
#   make            -> build/Payloader_BY_ChrisNWO.elf  (ONE file: manager +
#                      web UI + home-screen icon installer)
#   make preview    -> PC screenshots of every screen (needs gcc)
#   make test       -> PC logic tests under AddressSanitizer/UBSan
#   make serve      -> PC copy of the web UI on http://127.0.0.1:8085/
#   make send PS5_HOST=192.168.x.x   (optional, push over LAN)
#
# The payload catalog downloads over HTTPS with mbedTLS 3.6.0 linked
# statically (the same library and version PLK's pldmgr uses). The first
# build fetches it from GitHub into third_party/ (or run `make deps`).

PS5_HOST ?= ps5
PS5_PORT ?= 9021
VERSION  ?= 3.0
OUT      := Payloader_BY_ChrisNWO.elf

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
	$(error PS5_PAYLOAD_SDK is undefined)
endif

PYTHON ?= python3
B      := build
CFLAGS := -O2 -Wall -Werror -Isrc -DPAYLOADER_VERSION=\"$(VERSION)\"
# Only libraries that PLK's pldmgr links too; everything optional is
# resolved at run time with dlopen/dlsym (see src/payloader.c).
LIBS   := -lSceUserService

SRCS := src/payloader.c src/pl_core.inc src/pl_ui.inc src/pl_app.inc \
        src/pl_http.inc src/pl_clean.inc src/pl_catalog.inc src/pl_disk.inc \
        src/pl_net.h src/font.h

MBEDTLS_VER := 3.6.0
MBEDTLS_SRC := third_party/mbedtls-$(MBEDTLS_VER)
MBED_PS5    := $(B)/mbedtls-ps5
MBED_PC     := $(B)/mbedtls-pc
MBED_LIBS    = $(1)/library/libmbedtls.a $(1)/library/libmbedx509.a $(1)/library/libmbedcrypto.a

all: $(B)/$(OUT)

$(B):
	mkdir -p $@

$(B)/gen:
	mkdir -p $@

src/font.h: tools/gen_font.py
	$(PYTHON) $< > $@

# cover decoder (stb_image, public domain) — third-party code, no -Werror
$(B)/img.o: src/img.c src/stb_image.h | $(B)
	$(CC) -c -O2 -w -o $@ src/img.c

$(B)/gen/assets.c: assets/icon0.png assets/sce_sys/param.json web/index.html assets/cacert.pem | $(B)/gen
	$(PYTHON) tools/bin2c.py assets/icon0.png icon0_png > $@
	$(PYTHON) tools/bin2c.py assets/sce_sys/param.json param_json >> $@
	$(PYTHON) tools/bin2c.py web/index.html web_index_html >> $@
	$(PYTHON) tools/bin2c.py assets/cacert.pem cacert_pem --nul >> $@

# ---- mbedTLS -------------------------------------------------------------
$(MBEDTLS_SRC)/library/ssl_tls.c:
	mkdir -p third_party
	git clone -q --depth 1 --branch v$(MBEDTLS_VER) https://github.com/Mbed-TLS/mbedtls.git $(MBEDTLS_SRC)

deps: $(MBEDTLS_SRC)/library/ssl_tls.c

$(MBED_PS5)/library/libmbedtls.a: | $(MBEDTLS_SRC)/library/ssl_tls.c $(B)
	rm -rf $(MBED_PS5) && cp -r $(MBEDTLS_SRC) $(MBED_PS5)
	$(MAKE) -C $(MBED_PS5) CC=$(CC) AR=$(PS5_PAYLOAD_SDK)/bin/prospero-ar \
	    RANLIB=$(PS5_PAYLOAD_SDK)/bin/prospero-ranlib \
	    CFLAGS="-Os -ffunction-sections -fdata-sections" lib

$(MBED_PC)/library/libmbedtls.a: | $(MBEDTLS_SRC)/library/ssl_tls.c $(B)
	rm -rf $(MBED_PC) && cp -r $(MBEDTLS_SRC) $(MBED_PC)
	$(MAKE) -C $(MBED_PC) CC=gcc CFLAGS="-O1 -g" lib

$(B)/pl_net.o: src/pl_net.c src/pl_net.h $(MBED_PS5)/library/libmbedtls.a | $(B)
	$(CC) -c $(CFLAGS) -ffunction-sections -fdata-sections -I$(MBED_PS5)/include -o $@ src/pl_net.c

$(B)/$(OUT): $(SRCS) src/install.c $(B)/img.o $(B)/pl_net.o $(B)/gen/assets.c
	$(CC) $(CFLAGS) -DWITH_INSTALLER -o $@ src/payloader.c src/install.c \
	    $(B)/img.o $(B)/pl_net.o $(B)/gen/assets.c $(call MBED_LIBS,$(MBED_PS5)) $(LIBS) \
	    -Wl,--gc-sections

# ---- PC builds -----------------------------------------------------------
$(B)/pc_assets.c: web/index.html assets/cacert.pem | $(B)
	$(PYTHON) tools/bin2c.py web/index.html web_index_html > $@
	$(PYTHON) tools/bin2c.py assets/cacert.pem cacert_pem --nul >> $@

PC_NET = ../../src/pl_net.c -I../../src -I../mbedtls-pc/include $(call MBED_LIBS,../mbedtls-pc)

preview: $(B)/pc_assets.c $(MBED_PC)/library/libmbedtls.a
	mkdir -p $(B)/preview && cd $(B)/preview && rm -rf preview_fs && \
	$(PYTHON) ../../tools/make_preview_covers.py preview_fs && \
	gcc -DPREVIEW -O2 -I../../src -o prev ../../src/payloader.c ../../src/img.c \
	    ../pc_assets.c $(PC_NET) -lpthread -w && ./prev . > /dev/null

# logic tests + HTTPS client tests (local CA and server: tests/net_server.py)
test: $(B)/pc_assets.c $(MBED_PC)/library/libmbedtls.a
	mkdir -p $(B)/test && cd $(B)/test && rm -rf preview_fs && \
	$(PYTHON) ../../tools/make_preview_covers.py preview_fs && \
	gcc -DPREVIEW -O1 -g -fsanitize=address,undefined -I../../src -o t \
	    ../../tests/test_logic.c ../../src/img.c ../pc_assets.c $(PC_NET) -lpthread -w && \
	ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 ./t > /dev/null
	cd $(B)/test && sh ../../tests/run_net_tests.sh

serve: preview
	cd $(B)/preview && ./prev . --serve

send: $(B)/$(OUT)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $<

clean:
	rm -rf $(B)

.PHONY: all deps preview test serve send clean
