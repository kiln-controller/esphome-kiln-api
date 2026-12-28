# Tests for the kiln_api component on ESPHome's host platform: `make -C tests`
# Uses esphome from the PATH, or from make's ESPHOME variable: `make -C tests ESPHOME=/path/to/esphome`

ESPHOME ?= esphome
PROGRAM := .esphome/build/kiln-test/.pioenvs/kiln-test/program

.PHONY: test clean

test:
	# Without a max_temperature ESPHome uses 30 degrees, which rejects every firing
	@$(ESPHOME) config test_no_max_temperature.yaml 2>&1 | grep "set max_temperature" \
		|| { echo "FAIL a config without max_temperature is accepted"; exit 1; }
	@$(ESPHOME) config test_no_web_server.yaml 2>&1 | grep "add web_server" \
		|| { echo "FAIL a config without web_server is accepted"; exit 1; }
	$(ESPHOME) compile test_kiln_api.yaml
	rm -rf .esphome/prefs
	# Twice, to test what the kiln does after a reboot during a schedule
	KILN_TEST_CRASH=1 ESPHOME_PREFDIR=.esphome/prefs $(PROGRAM)
	ESPHOME_PREFDIR=.esphome/prefs $(PROGRAM)

clean:
	rm -rf .esphome
