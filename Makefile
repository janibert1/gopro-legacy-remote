CC_ARM64 ?= aarch64-linux-gnu-gcc
STRIP_ARM64 ?= aarch64-linux-gnu-strip
CC_HOST ?= gcc
CFLAGS := -Os -Wall -Wextra

.PHONY: all arm64 host preview clean

all: arm64

arm64: build/remote1_lcd

build/remote1_lcd: src/remote1_lcd.c
	@mkdir -p build
	$(CC_ARM64) -static $(CFLAGS) -o $@ $< -lrt
	$(STRIP_ARM64) $@

host: build/remote1_lcd_host

build/remote1_lcd_host: src/remote1_lcd.c
	@mkdir -p build
	$(CC_HOST) -O2 -Wall -Wextra -o $@ $< -lrt

preview: host
	./build/remote1_lcd_host --preview

clean:
	rm -rf build
