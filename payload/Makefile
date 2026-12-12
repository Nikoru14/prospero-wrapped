# Prospero Wrapped payload
#   make            build prospero-wrapped.elf (needs PS5_PAYLOAD_SDK)
#   make host       build a Linux binary for testing against a fake console tree
#   make send PS5_HOST=192.168.1.50   send the ELF to an ELF loader on port 9021

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ELF  := prospero-wrapped.elf
# Shown in the console notification; the release workflow sets it from the tag.
VERSION ?= dev
WEB  := ../web/index.html
SQL  := third_party/sqlite3
SQLITE_DEFS := -DSQLITE_OS_UNIX=1 -DSQLITE_THREADSAFE=0 -DSQLITE_TEMP_STORE=2 \
               -DSQLITE_OMIT_LOAD_EXTENSION=1 -DSQLITE_OMIT_DEPRECATED=1 \
               -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_DQS=0 -DSQLITE_UNTESTABLE=1

all: $(ELF)

assets.h: $(WEB) gen_assets.py
	python3 gen_assets.py $(WEB) $@

ifdef PS5_PAYLOAD_SDK
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk

sqlite3.o: $(SQL)/sqlite3.c
	$(CC) -Os -g0 $(SQLITE_DEFS) -c -o $@ $<

$(ELF): main.c assets.h sqlite3.o Makefile
	$(CC) -Wall -Werror -O2 -DWRAPPED_VERSION='"$(VERSION)"' -I$(SQL) -o $@ main.c sqlite3.o -lSceUserService

send: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)
else
$(ELF):
	@echo "Set PS5_PAYLOAD_SDK to the unpacked ps5-payload-sdk folder" >&2; false
endif

host-sqlite3.o: $(SQL)/sqlite3.c
	cc -O1 -g0 $(SQLITE_DEFS) -c -o $@ $<

host: main.c assets.h host-sqlite3.o
	cc -Wall -Werror -O1 -DWRAPPED_VERSION='"$(VERSION)"' -DHOST_BUILD -I$(SQL) -o prospero-wrapped-host main.c host-sqlite3.o -lm

clean:
	rm -f $(ELF) prospero-wrapped-host assets.h *.o

.PHONY: all host send clean
