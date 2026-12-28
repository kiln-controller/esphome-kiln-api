# Tests for the kiln_api component on ESPHome's host platform: `make -C tests`
# Uses esphome from the PATH, or from make's ESPHOME variable: `make -C tests ESPHOME=/path/to/esphome`

ESPHOME ?= esphome
PROGRAM := .esphome/build/kiln-test/.pioenvs/kiln-test/program

.PHONY: test clean

test:
	$(ESPHOME) compile test_kiln_api.yaml
	rm -rf .esphome/prefs
	ESPHOME_PREFDIR=.esphome/prefs $(PROGRAM)

clean:
	rm -rf .esphome
