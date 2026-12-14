# Domi smart home - convenience targets. Everything here wraps tools/domi.py
# and CMake; see docs/09_Install_and_Test.md for the full guide.
BUILD ?= build
PY    ?= python3

.PHONY: all hub test test-unit test-integration sanitize install demo avr-check doctor clean help

all: hub

hub:                ## build hub daemon, CLI, simulator and tests
	$(PY) tools/domi.py --build-dir $(BUILD) hub build

test: hub           ## unit + integration tests
	cd $(BUILD) && ctest --output-on-failure

test-unit: hub
	cd $(BUILD) && ctest --output-on-failure -R 'common|hub'

test-integration: hub
	cd $(BUILD) && ctest --output-on-failure -R integration

sanitize:           ## tests with AddressSanitizer + UBSan
	$(PY) tools/domi.py --build-dir build-asan hub build --sanitize
	cd build-asan && ctest --output-on-failure

install:            ## install the hub on this machine (sudo make install)
	$(PY) tools/domi.py --build-dir $(BUILD) hub install

demo: hub           ## simulated house on http://localhost:8080
	$(PY) tools/domi.py --build-dir $(BUILD) sim demo

avr-check:          ## compile all AVR firmware targets with avr-gcc
	$(PY) tools/domi.py fw avr-check

doctor:
	$(PY) tools/domi.py doctor

clean:
	rm -rf $(BUILD) build-asan

help:
	@grep -E '^[a-z-]+:.*## ' Makefile | sed 's/:.*## /\t/'
