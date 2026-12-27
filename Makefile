# SPDX-License-Identifier: GPL-3.0-or-later
.DEFAULT_GOAL := check
SDK_ROOT ?= $(abspath ../../..)
RTCP_ROOT ?= $(SDK_ROOT)/packages/third-party/rt-carplay
export SDK_ROOT RTCP_ROOT

.PHONY: check check-docs
check:
	$(MAKE) -C runtime check
check-docs:
	python3 "$(RTCP_ROOT)/scripts/check-docs.py" --root .
check-%:
	$(MAKE) -C runtime $@
