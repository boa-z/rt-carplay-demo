# SPDX-License-Identifier: GPL-3.0-or-later
.DEFAULT_GOAL := check
SDK_ROOT ?= $(abspath ../../..)
RTCP_ROOT ?= $(SDK_ROOT)/packages/third-party/rt-carplay
export SDK_ROOT RTCP_ROOT

.PHONY: check check-docs
check: check-ota check-usb-file-sync
	$(MAKE) -C runtime check
check-docs:
	python3 "$(RTCP_ROOT)/scripts/check-docs.py" --root .
check-%:
	$(MAKE) -C runtime $@

CHERRYUSB_ROOT ?= $(SDK_ROOT)/packages/third-party/cherryusb
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -MMD -MP
BUILD ?= build
$(BUILD):
	@mkdir -p $@

.PHONY: check-usb-file-sync
check-usb-file-sync: | $(BUILD)
	$(CC) $(CFLAGS) -Itests/usb_file_sync -I$(CHERRYUSB_ROOT)/common -I$(CHERRYUSB_ROOT)/class/adb tests/usb_file_sync/test_sync.c $(CHERRYUSB_ROOT)/class/adb/usbd_adb_sync.c -o $(BUILD)/test_usb_file_sync
	$(BUILD)/test_usb_file_sync

.PHONY: check-ota
check-ota:
	python3 tests/run_ota_worker.py
