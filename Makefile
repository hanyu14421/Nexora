# Dinit-style front end: the release build is four binaries, tests are a
# separate `make check` / `make check-igr` step, and installation uses PREFIX.
-include config.mk

PREFIX ?= /usr/local
BUILD_TYPE ?= MinSizeRel
WERROR ?= ON
BUILD_TESTS ?= OFF
BUILD_DEV_TOOLS ?= OFF
LTO ?= ON
SANITIZE ?=
INSTALL_SHUTDOWN_ALIASES ?= OFF
BUILD_DIR ?= build
GENERATOR ?=
DESTDIR ?=

ifneq ($(GENERATOR),)
  NX_GENERATOR := -G $(GENERATOR)
endif

NX_CMAKE_FLAGS = -DCMAKE_BUILD_TYPE=$(BUILD_TYPE) \
                 -DNEXORA_WERROR=$(WERROR) \
                 -DNEXORA_BUILD_TESTS=$(BUILD_TESTS) \
                 -DNEXORA_BUILD_DEV_TOOLS=$(BUILD_DEV_TOOLS) \
                 -DNEXORA_LTO=$(LTO) \
                 -DNEXORA_SANITIZE=$(SANITIZE) \
                 -DNEXORA_INSTALL_SHUTDOWN_ALIASES=$(INSTALL_SHUTDOWN_ALIASES)

.PHONY: all release debug check check-igr check-scenario check-all dev install clean distclean configure

all:
	cmake -S . -B $(BUILD_DIR) $(NX_GENERATOR) $(NX_CMAKE_FLAGS)
	cmake --build $(BUILD_DIR) --parallel
	@echo "Build complete; use \"make check\" for unit tests, \"make check-igr\" for integration tests, or \"make install\"."

check:
	cmake -S . -B $(BUILD_DIR) $(NX_GENERATOR) $(NX_CMAKE_FLAGS) \
	  -DNEXORA_BUILD_TESTS=ON
	cmake --build $(BUILD_DIR) --parallel
	(cd $(BUILD_DIR) && ctest -L unit --output-on-failure -j"$$(nproc)")

check-igr:
	cmake -S . -B $(BUILD_DIR) $(NX_GENERATOR) $(NX_CMAKE_FLAGS) \
	  -DNEXORA_BUILD_TESTS=ON
	cmake --build $(BUILD_DIR) --parallel
	(cd $(BUILD_DIR) && ctest -L integration --output-on-failure -j"$$(nproc)")

check-scenario:
	cmake -S . -B $(BUILD_DIR) $(NX_GENERATOR) $(NX_CMAKE_FLAGS) \
	  -DNEXORA_BUILD_TESTS=ON
	cmake --build $(BUILD_DIR) --parallel
	(cd $(BUILD_DIR) && ctest -L scenario --output-on-failure -j"$$(nproc)")

check-all:
	cmake -S . -B $(BUILD_DIR) $(NX_GENERATOR) $(NX_CMAKE_FLAGS) \
	  -DNEXORA_BUILD_TESTS=ON
	cmake --build $(BUILD_DIR) --parallel
	(cd $(BUILD_DIR) && ctest --output-on-failure -j"$$(nproc)")

dev:
	cmake -S . -B $(BUILD_DIR) $(NX_GENERATOR) $(NX_CMAKE_FLAGS) \
	  -DNEXORA_BUILD_DEV_TOOLS=ON
	cmake --build $(BUILD_DIR) --parallel

release: all

debug:
	cmake -S . -B $(BUILD_DIR) $(NX_GENERATOR) $(NX_CMAKE_FLAGS) \
	  -DCMAKE_BUILD_TYPE=Debug
	cmake --build $(BUILD_DIR) --parallel

install: all
	cmake --install $(BUILD_DIR) --prefix "$(PREFIX)"

configure:
	./configure

clean:
	@if [ -f $(BUILD_DIR)/CMakeCache.txt ]; then 	  cmake --build $(BUILD_DIR) --target clean; 	fi

distclean: clean
	rm -rf $(BUILD_DIR) 2>/dev/null || true
	rm -f config.mk
