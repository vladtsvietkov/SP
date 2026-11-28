IMAGE ?= stm32c0-wokwi-build:local
DOCKER ?= docker
DW_BUILD_ID ?= lab4-local
DW_TICK_HZ ?= 1000
DW_STACK_CHECK ?= 2
BUILD_DIR ?= build-product-1000
DW_DIAGNOSTIC ?= 0
RUNTIME_SOURCE ?= Platform/runtime.c

.PHONY: image build clean

image:
	$(DOCKER) build -t $(IMAGE) docker

build: image
	$(DOCKER) run --rm -v "$(CURDIR):/workspace" -w /workspace \
		--user "$(shell id -u):$(shell id -g)" $(IMAGE) \
		make -C firmware all DW_BUILD_ID=$(DW_BUILD_ID) DW_TICK_HZ=$(DW_TICK_HZ) DW_STACK_CHECK=$(DW_STACK_CHECK) BUILD_DIR=$(BUILD_DIR) DW_DIAGNOSTIC=$(DW_DIAGNOSTIC) RUNTIME_SOURCE=$(RUNTIME_SOURCE)

clean:
	$(MAKE) -C firmware clean

.PHONY: flash monitor
flash:
	@echo "VS Code: Wokwi: Start Simulator (or restart); firmware/build/firmware.hex"
monitor:
	@echo "Wokwi Serial Monitor, 115200 8N1; RFC2217 localhost:4447 while running"

HOST_CC ?= cc
.PHONY: test coverage check-layers media
test: check-layers
	mkdir -p build-tests
	rm -f build-tests/*.gcda build-tests/*.gcno
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror --coverage -Ifirmware/Devices -Ifirmware/App firmware/Devices/sensors.c firmware/Devices/sd.c firmware/App/dew.c tests/test_dewwindow.c -lm -o build-tests/test
	./build-tests/test
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/App firmware/App/episode.c firmware/App/journal.c tests/test_lab3.c -o build-tests/test_lab3
	./build-tests/test_lab3
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/Devices -Ifirmware/App firmware/Devices/sd.c firmware/App/journal.c tests/test_storage_powercut.c -o build-tests/test_storage_powercut
	./build-tests/test_storage_powercut
coverage: test
	python3 tools/coverage.py
check-layers:
	python3 tools/check_layers.py
media:
	python3 tools/init_media.py
