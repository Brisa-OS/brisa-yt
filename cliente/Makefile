# Brisa YT — cliente (tablet). No Buildroot: package/yt/tv.mk. Fora dele: make ESTACAO=caminho/de/estacao.h
ESTACAO ?= ../../../buildroot-ext/package/comum
PKG_CONFIG ?= pkg-config
override CFLAGS += -std=gnu99 -O2 -Wall -Wno-format-truncation -I$(ESTACAO) $(shell $(PKG_CONFIG) --cflags cairo cairo-xlib x11)
LIBS = $(shell $(PKG_CONFIG) --libs cairo cairo-xlib x11) -lpthread -lm
yt: yt.c
	$(CC) $(CFLAGS) -o $@ yt.c $(LIBS) $(LDFLAGS)
clean:
	rm -f yt
