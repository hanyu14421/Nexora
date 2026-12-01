# Meson front end: the release build is five binaries, tests are a separate
# `make check` / `make check-igr` step, and installation uses PREFIX.
-include config.mk

PREFIX ?= /usr/local
BUILD_TYPE ?= MinSizeRel
WERROR ?= ON
BUILD_TESTS ?= OFF
BUILD_DEV_TOOLS ?= OFF
LTO ?= ON
SANITIZE ?=
INSTALL_SHUTDOWN_ALIASES ?= OFF
BUILD_FUZZERS ?= OFF
BUILD_DIR ?= build
DESTDIR ?=
NPROC ?= $(shell nproc 2>/dev/null || echo 2)

nx_bool = $(if $(filter ON on YES yes TRUE true 1,$(1)),true,false)

ifeq ($(BUILD_TYPE),Debug)
  NX_MESON_BUILD_TYPE := debug
else ifeq ($(BUILD_TYPE),Release)
  NX_MESON_BUILD_TYPE := release
else ifeq ($(BUILD_TYPE),RelWithDebInfo)
  NX_MESON_BUILD_TYPE := debugoptimized
else
  NX_MESON_BUILD_TYPE := minsize
endif

# LTO applies only to optimised builds; Debug keeps it off.
ifeq ($(NX_MESON_BUILD_TYPE),debug)
  NX_MESON_LTO := false
else
  NX_MESON_LTO := $(call nx_bool,$(LTO))
endif

ifeq ($(strip $(SANITIZE)),)
  NX_MESON_SANITIZE := none
else
  NX_MESON_SANITIZE := $(SANITIZE)
endif

NX_MESON_FLAGS = --buildtype=$(NX_MESON_BUILD_TYPE) \
                 -Dnx_werror=$(call nx_bool,$(WERROR)) \
                 -Dtests=$(call nx_bool,$(BUILD_TESTS)) \
                 -Ddev_tools=$(call nx_bool,$(BUILD_DEV_TOOLS)) \
                 -Db_lto=$(NX_MESON_LTO) \
                 -Db_sanitize=$(NX_MESON_SANITIZE) \
                 -Dinstall_shutdown_aliases=$(call nx_bool,$(INSTALL_SHUTDOWN_ALIASES)) \
                 -Dfuzzers=$(call nx_bool,$(BUILD_FUZZERS))

define nx_setup
if [ -f "$(BUILD_DIR)/meson-private/coredata.dat" ]; then \
  meson setup --reconfigure "$(BUILD_DIR)" $(1) --prefix="$(PREFIX)"; \
else \
  meson setup "$(BUILD_DIR)" $(1) --prefix="$(PREFIX)"; \
fi
endef

.PHONY: all release debug check check-igr check-scenario check-all dev install clean distclean configure

all:
	@$(call nx_setup,$(NX_MESON_FLAGS))
	meson compile -C $(BUILD_DIR) -j $(NPROC)
	@echo "Build complete; use \"make check\" for unit tests, \"make check-igr\" for integration tests, or \"make install\"."

check:
	@$(call nx_setup,$(NX_MESON_FLAGS) -Dtests=true)
	meson compile -C $(BUILD_DIR) -j $(NPROC)
	meson test -C $(BUILD_DIR) --suite unit --print-errorlogs --num-processes $(NPROC)

check-igr:
	@$(call nx_setup,$(NX_MESON_FLAGS) -Dtests=true)
	meson compile -C $(BUILD_DIR) -j $(NPROC)
	meson test -C $(BUILD_DIR) --suite integration --print-errorlogs --num-processes $(NPROC)

check-scenario:
	@$(call nx_setup,$(NX_MESON_FLAGS) -Dtests=true)
	meson compile -C $(BUILD_DIR) -j $(NPROC)
	meson test -C $(BUILD_DIR) --suite scenario --print-errorlogs --num-processes $(NPROC)

check-all:
	@$(call nx_setup,$(NX_MESON_FLAGS) -Dtests=true)
	meson compile -C $(BUILD_DIR) -j $(NPROC)
	meson test -C $(BUILD_DIR) --print-errorlogs --num-processes $(NPROC)

dev:
	@$(call nx_setup,$(NX_MESON_FLAGS) -Ddev_tools=true)
	meson compile -C $(BUILD_DIR) -j $(NPROC)

release: all

debug:
	@$(call nx_setup,$(NX_MESON_FLAGS) --buildtype=debug -Db_lto=false)
	meson compile -C $(BUILD_DIR) -j $(NPROC)

install: all
	@$(call nx_setup,$(NX_MESON_FLAGS))
	meson compile -C $(BUILD_DIR) -j $(NPROC)
	DESTDIR="$(DESTDIR)" meson install -C $(BUILD_DIR)

configure:
	./configure

clean:
	@if [ -f "$(BUILD_DIR)/meson-private/coredata.dat" ]; then meson compile -C $(BUILD_DIR) clean; fi

distclean: clean
	rm -rf $(BUILD_DIR) 2>/dev/null || true
	rm -f config.mk
