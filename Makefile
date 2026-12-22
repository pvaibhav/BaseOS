.DEFAULT_GOAL := help

TARGETS ?=
TARGET ?= rg40xxv
BUILD_TARGETS = $(if $(TARGETS),$(TARGETS),$(if $(filter command line,$(origin TARGET)),$(TARGET),))
DISK ?=
DEVICE ?=
PASS ?= root
IMAGE ?=
FIRMWARE_DIR ?=
STAMP ?=

.PHONY: help fetch build release upload-draft tools rootfs native image update modules usb-audio vulkan \
        stockmod prepare verify cache-pack flash validate \
        test test-host test-docker test-prepared test-emulation test-image test-all

help: ## Show available targets
	@printf "BaseOS build, prepare, device, and test targets:\n\n"
	@awk 'BEGIN {FS = ":.*## "} /^[a-zA-Z0-9_-]+:.*## / { printf "  make %-18s %s\n", $$1, $$2 }' $(MAKEFILE_LIST)
	@printf "\nCommon variables:\n"
	@printf "  TARGET=rg40xxv          Single device target (default: rg40xxv)\n"
	@printf "  TARGETS=\"rg40xxv rgsp\"  One or more targets (default: all)\n"
	@printf "  JOBS=2                  Concurrent model builds (default: 2)\n"
	@printf "  DISK=diskN              macOS SD card disk for flash\n"
	@printf "  DEVICE=ip|adb:serial    Device address for validate\n"
	@printf "  IMAGE=/path/to.img      Stock/StockMod image for prepare\n"
	@printf "  FIRMWARE_DIR=/path/dir  Firmware directory for stockmod\n"

fetch: ## Download and verify prepared vendor inputs (TARGETS=...)
	./build/prepare/fetch-prepared.sh $(BUILD_TARGETS)

build: ## Build release .img.zip and .bosupd artifacts (TARGETS=...)
	./build/scripts/build-all.sh $(BUILD_TARGETS)

release: ## Prepare or resume a tested release for every model (no upload)
	./build/scripts/build-all.sh --release $(BUILD_TARGETS)

upload-draft: ## Upload verified assets to the existing tagged GitHub draft
	./build/scripts/build-all.sh --upload-draft $(BUILD_TARGETS)

tools: ## Build shared static aarch64 tools into work/tools
	./build/scripts/build-tools.sh

rootfs: ## Build rootfs archive for TARGET
	./build/scripts/build-rootfs.sh $(TARGET)

native: ## Build containerized H700 fast native boot loader for TARGET
	./build/scripts/build-native-boot.sh $(TARGET)

image: ## Compose flashable SD image for TARGET (stock bootloader)
	./build/scripts/build-image.sh $(TARGET)

update: ## Package .bosupd update payload for TARGET
	./build/scripts/build-update.sh $(TARGET)

modules: ## Build out-of-tree H700 kernel modules for TARGET
	./build/scripts/build-h700-modules.sh $(TARGET)

usb-audio: ## Build USB audio modules for TARGET if needed
	./build/scripts/build-usb-audio-modules.sh $(TARGET)

vulkan: ## Build Mesa PanVK driver and Vulkan loader into work/vulkan
	./build/scripts/build-vulkan.sh

stockmod: ## Prepare and build from local firmware directory (FIRMWARE_DIR=...)
	@test -n "$(FIRMWARE_DIR)" || { echo "usage: make stockmod FIRMWARE_DIR=/path/to/firmware [TARGETS=...]"; exit 2; }
	./build/scripts/build-stockmod.sh "$(FIRMWARE_DIR)" $(BUILD_TARGETS)

prepare: ## Prepare one target from a vendor .img (TARGET=... IMAGE=...)
	@test -n "$(IMAGE)" || { echo "usage: make prepare TARGET=rg40xxv IMAGE=/path/to/vendor.img"; exit 2; }
	./build/prepare/prepare-stock.sh "$(TARGET)" "$(IMAGE)"

verify: ## Gate prepared inputs for TARGET against vendor assumptions
	./build/prepare/verify-target.sh "$(TARGET)"

cache-pack: ## Pack prepared inputs for all models into a release bundle
	./build/prepare/cache-pack.sh $(STAMP)

flash: ## Flash built image for TARGET to SD card (DISK=diskN)
	./build/deploy/flash-card.sh "$(TARGET)" $(DISK)

validate: ## Validate a booted device over SSH or adb (TARGET=... DEVICE=...)
	@test -n "$(DEVICE)" || { echo "usage: make validate TARGET=rg40xxv DEVICE=<ip|adb:serial> [PASS=root]"; exit 2; }
	./build/deploy/validate-on-device.sh "$(TARGET)" "$(DEVICE)" "$(PASS)"

test: ## Run unit and policy tests in Docker (no prepared inputs)
	./tests/run.sh unit

test-host: test

test-docker: ## Run isolated regression tests (requires Git history)
	./tests/run.sh docker

test-prepared: ## Run tests requiring prepared inputs (make fetch first)
	./tests/run.sh prepared

test-emulation: ## Run Unicorn/Capstone bootloader emulation tests
	./tests/run.sh emulation

test-image: ## Run QEMU boot and update roundtrip tests for TARGET
	./tests/run.sh image "$(TARGET)"

test-all: ## Run unit, docker, and prepared test tiers
	./tests/run.sh unit docker prepared
