IMAGE ?= stm32c0-wokwi-build:local
DOCKER ?= docker
DW_BUILD_ID ?= lab5-adc-v1
DW_TICK_HZ ?= 1000
DW_STACK_CHECK ?= 2
BUILD_DIR ?= build-lab5
DW_DIAGNOSTIC ?= 0
RUNTIME_SOURCE ?= Platform/qp_bsp.c
OPT ?= -Os

.PHONY: image build clean

image:
	$(DOCKER) build -t $(IMAGE) docker

build: image
	$(DOCKER) run --rm -v "$(CURDIR):/workspace" -w /workspace \
		--user "$(shell id -u):$(shell id -g)" $(IMAGE) \
		make -C firmware all DW_BUILD_ID=$(DW_BUILD_ID) DW_TICK_HZ=$(DW_TICK_HZ) DW_STACK_CHECK=$(DW_STACK_CHECK) BUILD_DIR=$(BUILD_DIR) DW_DIAGNOSTIC=$(DW_DIAGNOSTIC) RUNTIME_SOURCE=$(RUNTIME_SOURCE) OPT=$(OPT)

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
	python3 tests/test_isr_pool.py $(POOL_SOURCE)
	mkdir -p build-tests
	rm -f build-tests/*.gcda build-tests/*.gcno
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror --coverage -Ifirmware/Devices -Ifirmware/App firmware/Devices/sensors.c firmware/Devices/sd.c firmware/App/dew.c tests/test_dewwindow.c -lm -o build-tests/test
	./build-tests/test
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/App firmware/App/episode.c firmware/App/journal.c tests/test_lab3.c -o build-tests/test_lab3
	./build-tests/test_lab3
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/Devices -Ifirmware/App firmware/Devices/sd.c firmware/App/journal.c tests/test_storage_powercut.c -o build-tests/test_storage_powercut
	./build-tests/test_storage_powercut
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror -Ifirmware/App -Ifirmware/Devices tests/test_fixed_math.c firmware/App/fixed_math.c firmware/Devices/sensors.c -lm -o build-tests/test_fixed_math
	./build-tests/test_fixed_math
coverage: test
	python3 tools/coverage.py
check-layers:
	python3 tools/check_layers.py
media:
	python3 tools/init_media.py

.PHONY: test-qp
test: test-qp test-i2c-async
.PHONY: test-i2c-async
test-i2c-async:
	mkdir -p build-tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Ifirmware/Devices tests/test_i2c_async.c firmware/Devices/i2c_async.c -o build-tests/test_i2c_async
	./build-tests/test_i2c_async
test-qp:
	mkdir -p build-tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -DDW_TICK_HZ=1000 -DDW_BUILD_ID=\"host-test\" -Ifirmware/App -Ifirmware/Devices -Ifirmware/Middlewares/qpc/ports/posix-qv -Ifirmware/Middlewares/qpc/include tests/test_qp_chain.c firmware/App/ao_ntc.c firmware/App/ao_controller.c firmware/App/ao_output.c firmware/App/ao_dht.c firmware/App/ao_bmp.c firmware/App/fixed_math.c firmware/App/dew.c firmware/App/episode.c firmware/App/journal.c firmware/Devices/sd_async.c firmware/Devices/sensors.c firmware/Middlewares/qpc/ports/posix-qv/qf_port.c $(addprefix firmware/Middlewares/qpc/src/qf/,qep_hsm.c qf_act.c qf_qact.c qf_actq.c qf_qeq.c qf_defer.c qf_dyn.c qf_mem.c qf_ps.c qf_time.c) -pthread -lm -o build-tests/test_qp_chain
	./build-tests/test_qp_chain
	./build-tests/test_qp_chain --stale-timer
	./build-tests/test_qp_chain --clock-wrap
	./build-tests/test_qp_chain --late-done
	./build-tests/test_qp_chain --limits-during-sd

.PHONY: test-async-storage
test: test-async-storage
test-async-storage:
	mkdir -p build-tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -DDW_TEST_ASYNC -Ifirmware/Devices -Ifirmware/App firmware/Devices/sd.c firmware/Devices/sd_async.c firmware/App/journal.c tests/test_storage_powercut.c -o build-tests/test_async_storage
	./build-tests/test_async_storage
