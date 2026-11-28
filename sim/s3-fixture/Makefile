WASI_CC ?= $(HOME)/.wokwi/wasi-sdk/bin/clang

dew-stimulus.chip.wasm: dew-stimulus.c wokwi-api.h
	$(WASI_CC) -Os -Wall -Wextra -Werror -isystem . -nostartfiles \
		-Wl,--import-memory -Wl,--export-table -Wl,--no-entry $< -o $@
