# One non-recursive build (ADR-0023). Only src/ and tests/ are searched,
# so reference/ is never compiled, linked, linted or formatted (C-007).

PROFILE      ?= release
LAB_WRAP     ?= none
PYTHON       ?= python3
CLANG_FORMAT ?= clang-format
CLANG_TIDY   ?= clang-tidy
CPPCHECK     ?= cppcheck
PROFILES := release debug asan tsan profile

ifeq ($(filter $(PROFILE),$(PROFILES)),)
$(error PROFILE must be one of: $(PROFILES))
endif

B       := build/$(PROFILE)
UNAME_S := $(shell uname -s)

CFLAGS_release := -O2 -DNDEBUG
CFLAGS_debug   := -O0 -g3
CFLAGS_asan    := -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
CFLAGS_tsan    := -O1 -g -fsanitize=thread
CFLAGS_profile := -O2 -g -fno-omit-frame-pointer -DNDEBUG
LDFLAGS_asan   := -fsanitize=address,undefined
LDFLAGS_tsan   := -fsanitize=thread

ifeq ($(UNAME_S),Linux)
LSAN := 1
else
LSAN := 0
endif

# Recursive on purpose: CHECK_CFLAGS is appended only for test objects and
# must not run pkg-config while `make all` is reading this file.
ALL_CPPFLAGS = -D_POSIX_C_SOURCE=200809L -Isrc $(CPPFLAGS)
ALL_CFLAGS   = -std=c11 -pedantic -Wall -Wextra -Werror $(CFLAGS_$(PROFILE)) -pthread $(CFLAGS)
ALL_LDFLAGS  = $(LDFLAGS_$(PROFILE)) -pthread $(LDFLAGS)
DEPFLAGS     := -MMD -MP

ifeq ($(PROFILE),asan)
export ASAN_OPTIONS = detect_leaks=$(LSAN):strict_string_checks=1:check_initialization_order=1
export UBSAN_OPTIONS = print_stacktrace=1:halt_on_error=1
endif
ifeq ($(PROFILE),tsan)
export TSAN_OPTIONS = halt_on_error=1:second_deadlock_stack=1
endif

CHECK_CFLAGS = $(patsubst -I%,-isystem %,$(shell pkg-config --cflags check)) -Itests
CHECK_LIBS   = $(shell pkg-config --libs check)

CORE_SRCS   := $(wildcard src/common/*.c src/core/*.c)
SERVER_SRCS := $(filter-out src/server/main.c,$(wildcard src/server/*.c src/server/*/*.c))
CLIENT_SRCS := $(filter-out src/client/main.c,$(wildcard src/client/*.c))
DERIVED_SRCS := src/server/options.c src/server/main.c src/server/socks5/session.c src/server/socks5/server.c \
                src/common/buffer.c src/common/buffer.h src/common/util.h \
                src/common/parser.c src/common/parser.h \
                src/common/netutil.c src/common/netutil.h \
                src/common/cli.c src/common/cli.h \
                src/core/selector.c src/core/selector.h \
                src/core/stm.c src/core/stm.h \
                src/core/resolver.c src/core/resolver.h \
                tests/common/buffer_test.c tests/common/parser_test.c \
                tests/common/netutil_test.c tests/core/selector_test.c \
                tests/core/stm_test.c

LINK_OBJS := $(B)/tests/core/link_a.o $(B)/tests/core/link_b.o
LINK_BIN  := $(B)/tests/core/link_test

TEST_SRCS   := $(shell find tests -name '*_test.c' | sort)

CORE_OBJS   := $(patsubst %.c,$(B)/%.o,$(CORE_SRCS))
SERVER_OBJS := $(patsubst %.c,$(B)/%.o,$(SERVER_SRCS))
CLIENT_OBJS := $(patsubst %.c,$(B)/%.o,$(CLIENT_SRCS))
MAIN_OBJS   := $(B)/src/server/main.o $(B)/src/client/main.o
TEST_OBJS   := $(patsubst %.c,$(B)/%.o,$(TEST_SRCS)) $(B)/tests/support/test_main.o
PROG_OBJS   := $(CORE_OBJS) $(SERVER_OBJS) $(CLIENT_OBJS) $(MAIN_OBJS)

CORE_A   := $(if $(CORE_SRCS),$(B)/libcore.a)
SERVER_A := $(if $(SERVER_SRCS),$(B)/libserver.a)
CLIENT_A := $(if $(CLIENT_SRCS),$(B)/libclient.a)

TEST_BINS := $(patsubst tests/%.c,$(B)/tests/%,$(TEST_SRCS))

.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
LAB_WRAP  ?= none
LAB_WRAPS := none gdbserver valgrind

.PHONY: all hooks test conformance stress-smoke clean check-dep release debug asan tsan profile lint format \
        format-check lab lab-down lab-tmux report diagrams dist FORCE

all: hooks bin/socks5d bin/socks5ctl

hooks:
	sh tools/agents/ensure-git-hooks.sh

release debug profile:
	$(MAKE) PROFILE=$@ all

asan tsan:
	$(MAKE) PROFILE=$@ all test

bin/socks5d bin/socks5ctl: bin/%: $(B)/bin/% FORCE | bin
	@cmp -s $< $@ || cp $< $@

FORCE:

bin $(B) $(B)/bin:
	mkdir -p $@

$(B)/bin/socks5d: $(B)/src/server/main.o $(SERVER_A) $(CORE_A) | $(B)/bin
	$(CC) $(ALL_LDFLAGS) -o $@ $(B)/src/server/main.o $(SERVER_A) $(CORE_A)

$(B)/bin/socks5ctl: $(B)/src/client/main.o $(CLIENT_A) $(CORE_A) | $(B)/bin
	$(CC) $(ALL_LDFLAGS) -o $@ $(B)/src/client/main.o $(CLIENT_A) $(CORE_A)

# One target per object directory, so `make -j` creates each directory once
# instead of racing inside the compile recipes (criterion 12).
OBJ_DIRS := $(sort $(patsubst %/,%,$(dir $(PROG_OBJS) $(TEST_OBJS) $(LINK_OBJS))))

$(OBJ_DIRS):
	mkdir -p $@

ifneq ($(CORE_SRCS),)
$(B)/libcore.a: $(CORE_OBJS) | $(B)
	rm -f $@
	$(AR) rcs $@ $(CORE_OBJS)
endif

ifneq ($(SERVER_SRCS),)
$(B)/libserver.a: $(SERVER_OBJS) | $(B)
	rm -f $@
	$(AR) rcs $@ $(SERVER_OBJS)
endif

ifneq ($(CLIENT_SRCS),)
$(B)/libclient.a: $(CLIENT_OBJS) | $(B)
	rm -f $@
	$(AR) rcs $@ $(CLIENT_OBJS)
endif

$(B)/%.o: %.c | $(OBJ_DIRS)
	$(CC) $(DEPFLAGS) $(ALL_CPPFLAGS) $(ALL_CFLAGS) \
		$(if $(filter $(TEST_OBJS),$@),$(CHECK_CFLAGS)) -c $< -o $@

$(TEST_OBJS): | check-dep

# libcore.a is last: a single-pass linker does not rescan an earlier archive
# for symbols first referenced by libserver.a or libclient.a.
$(TEST_BINS): $(B)/tests/%: $(B)/tests/%.o $(B)/tests/support/test_main.o \
		$(SERVER_A) $(CLIENT_A) $(CORE_A) | check-dep $(OBJ_DIRS)
	$(CC) $(ALL_LDFLAGS) -o $@ $< $(B)/tests/support/test_main.o \
		$(SERVER_A) $(CLIENT_A) $(CORE_A) $(CHECK_LIBS)

check-dep:
	@pkg-config --exists check >/dev/null 2>&1 || { \
		echo "check not found: apt install check libsubunit-dev pkg-config, or brew install check pkg-config"; \
		exit 1; \
	}

$(LINK_BIN): $(LINK_OBJS) $(CORE_A)
	$(CC) $(ALL_LDFLAGS) -o $@ $^

LINT_SRCS   := $(CORE_SRCS) $(SERVER_SRCS) $(CLIENT_SRCS) src/server/main.c src/client/main.c
FORMAT_SRCS  = $(shell find src tests -name '*.[ch]' | sort)

lint:
	sh tools/lint/check-attribution.sh $(DERIVED_SRCS)
	$(CPPCHECK) --std=c11 --enable=warning,performance,portability --error-exitcode=1 \
		--inline-suppr --suppress=missingIncludeSystem -D_POSIX_C_SOURCE=200809L -Isrc \
		--quiet $(LINT_SRCS)
	$(CLANG_TIDY) --quiet $(LINT_SRCS) -- $(ALL_CPPFLAGS) -std=c11

format:
	$(CLANG_FORMAT) -i $(FORMAT_SRCS)

format-check:
	$(CLANG_FORMAT) --dry-run --Werror $(FORMAT_SRCS)

test: $(TEST_BINS) $(LINK_BIN)
	sh tools/test/run-unit.sh $(TEST_BINS) $(LINK_BIN)

conformance: all
	@$(PYTHON) -m pytest --version >/dev/null 2>&1 || { \
		echo "pytest unavailable. Install tools/conformance/requirements.txt for the selected Python." >&2; \
		exit 1; \
	}
	SOCKS5D="$(abspath $(B)/bin/socks5d)" SOCKS5CTL="$(abspath $(B)/bin/socks5ctl)" \
		SOCKS5D_WRAPPER="$(WRAPPER)" \
		$(if $(findstring valgrind,$(WRAPPER)),CONFORMANCE_TIME_SCALE=10,) \
		$(PYTHON) -m pytest tools/conformance

stress-smoke: all
	SOCKS5D="$(abspath $(B)/bin/socks5d)" SOCKS5CTL="$(abspath $(B)/bin/socks5ctl)" \
		PROFILE="$(PROFILE)" PYTHON="$(PYTHON)" sh tools/stress/smoke.sh

report:
	sh tools/report/build.sh

diagrams:
	sh tools/diagrams/export.sh

dist:
	sh tools/dist/dist.sh

lab:
	@case "$(LAB_WRAP)" in none|gdbserver|valgrind) ;; \
		*) echo "LAB_WRAP must be none, gdbserver or valgrind" >&2; exit 2 ;; esac
	@docker compose version >/dev/null 2>&1 || { echo "Docker Compose v2 is required" >&2; exit 1; }
	@if [ "$(LAB_WRAP)" = gdbserver ]; then \
		echo "Connect a debugger to 127.0.0.1:2345 and continue the proxy to finish startup."; fi
	PROFILE="$(PROFILE)" LAB_WRAP="$(LAB_WRAP)" GIT_COMMIT="$$(git rev-parse --short HEAD)" \
		docker compose build proxy
	PROFILE="$(PROFILE)" LAB_WRAP="$(LAB_WRAP)" \
		docker compose up --no-build --pull never --detach

lab-down:
	docker compose --profile profile down --volumes --remove-orphans

lab-tmux:
	@command -v tmux >/dev/null 2>&1 || { echo "Install tmux to use make lab-tmux." >&2; exit 1; }
	@if ! docker compose ps --status running --services proxy | grep -qx proxy; then \
		$(MAKE) lab; fi
	sh tools/lab/tmux.sh

clean:
	rm -rf build bin

-include $(PROG_OBJS:.o=.d) $(TEST_OBJS:.o=.d) $(LINK_OBJS:.o=.d)
