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
               src/wizard_html.c src/qrcode_js.c src/seed_patch.c \
               src/cookie_jar.c src/diag.c src/diag_html.c

CFLAGS := -Wall -Wextra -O2 -g
LDLIBS := -lpthread -lSceSystemService -lSceUserService

# Vendored SQLite amalgamation (public domain, see src/third_party/sqlite3/).
# Trim features we don't need so the ELF stays small, and quiet the warnings
# -Wall / -Wextra would raise on the amalgamation's bundled source.
SQLITE_SRC := src/third_party/sqlite3/sqlite3.c
SQLITE_OBJ := src/third_party/sqlite3/sqlite3.o
SQLITE_CFLAGS := \
    -O2 -g \
    -DSQLITE_OMIT_LOAD_EXTENSION \
    -DSQLITE_OMIT_AUTHORIZATION \
    -DSQLITE_OMIT_PROGRESS_CALLBACK \
    -DSQLITE_OMIT_SHARED_CACHE \
    -DSQLITE_OMIT_DEPRECATED \
    -DSQLITE_OMIT_TRACE \
    -DSQLITE_DEFAULT_MEMSTATUS=0 \
    -DSQLITE_THREADSAFE=1 \
    -DSQLITE_TEMP_STORE=2 \
    -DSQLITE_USE_URI=1 \
    -Wno-everything

all: $(ELF) $(UNMOUNT_ELF)

$(SQLITE_OBJ): $(SQLITE_SRC)
	$(CC) $(SQLITE_CFLAGS) -c -o $@ $<

$(ELF): $(SRCS) $(SQLITE_OBJ) \
        src/sha256.h src/http_server.h src/seed_patch.h src/cookie_jar.h \
        src/diag.h
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(SQLITE_OBJ) $(LDLIBS)

$(UNMOUNT_ELF): src/amunmount.c
	$(CC) $(CFLAGS) -o $@ src/amunmount.c

clean:
	rm -f $(ELF) $(UNMOUNT_ELF) $(SQLITE_OBJ)

test: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)

.PHONY: all clean test
