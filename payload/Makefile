# SPDX-License-Identifier: GPL-3.0-or-later
#
# ps5apple payload - build with the ps5-payload-dev SDK.
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
#   make
#
# Credits: BackPork (BestPig), spotless (abhi245y), ps5-payload-dev SDK.

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK is undefined)
endif

ELF         := ps5apple.elf
UNMOUNT_ELF := amunmount.elf
SRCS        := src/ps5apple.c src/sha256.c \
               src/http_server.c src/setup_html.c src/success_html.c \
               src/wizard_html.c src/qrcode_js.c src/seed_patch.c

CFLAGS := -Wall -Wextra -O2 -g
LDLIBS := -lpthread -lSceSystemService -lSceUserService

all: $(ELF) $(UNMOUNT_ELF)

$(ELF): $(SRCS) src/sha256.h src/http_server.h src/seed_patch.h
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDLIBS)

$(UNMOUNT_ELF): src/amunmount.c
	$(CC) $(CFLAGS) -o $@ src/amunmount.c

clean:
	rm -f $(ELF) $(UNMOUNT_ELF)

test: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)

.PHONY: all clean test
