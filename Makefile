CC = cc
CPPFLAGS += -Icommon -Iserver -D_POSIX_C_SOURCE=200809L
CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -g

NET = common/net.c
GROUPS = server/groups.c
STORAGE = server/storage.c
TRANSFER = server/transfer.c server/commands_storage.c
AUTH = server/auth.c
AUDIT = server/audit.c server/commands_audit.c
SERVER = server/main.c $(AUDIT) server/commands_groups.c server/persistence.c $(AUTH) $(GROUPS) $(STORAGE) $(TRANSFER) $(NET)
HEADERS = $(wildcard common/*.h server/*.h)

GROUP_TESTS = build/test_groups build/test_group_transaction build/test_group_members
TRANSFER_TESTS = build/test_transfer $(patsubst tests/test_storage2/%.c,build/%,$(wildcard tests/test_storage2/test_*.c))

.PHONY: all server client test test-auth test-groups test-storage test-transfer test-week3 test-week4 test-storage3 test-connection test-e2e clean
all: server client

server: build/server
client: build/client

build:
	mkdir -p build

# Enable both handlers once the storage branch publishes its API.
ifeq ($(shell grep -qw cmd_copy server/commands_storage.h && grep -qw cmd_move server/commands_storage.h && echo yes),yes)
test: test-storage3
W4_FLAGS = --storage
build/server: CPPFLAGS += -DSYNCSPACE_STORAGE_W4
else
# The storage branch also updates the C1 symlink expectation.
test-week4: build/test_storage3_c2_commands build/test_storage3_c3_workflow
endif

build/server: $(SERVER) $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSYNCSPACE_PERSISTENT $(filter %.c,$^) -pthread -lsqlite3 -o $@

build/client: client/main.c $(NET) common/commands.h common/net.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -o $@

build/test_auth: tests/test_auth.c $(AUTH) common/api.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -pthread -o $@

$(GROUP_TESTS): build/%: tests/%.c $(GROUPS) tests/mocks/mock_storage.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -pthread -o $@

build/test_commands_groups build/test_w4_groups: build/%: tests/%.c $(GROUPS) server/commands_groups.c $(NET) tests/mocks/mock_storage.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -pthread -o $@

build/test_storage3_%: tests/test_storage3/test_%.c $(TRANSFER) $(STORAGE) $(NET) tests/mocks/mock_groups.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -pthread -o $@

build/test_storage: tests/test_storage.c $(STORAGE) common/api.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -o $@

build/test_transfer build/test_storage_manage: build/%: tests/%.c $(TRANSFER) $(STORAGE) $(NET) tests/mocks/mock_groups.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -pthread -o $@

build/test_c%: tests/test_storage2/test_c%.c $(TRANSFER) $(STORAGE) $(NET) tests/mocks/mock_groups.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -pthread -o $@

build/test_audit: tests/test_audit.c $(AUDIT) $(NET) $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -pthread -lsqlite3 -o $@

test-week3: build/test_audit build/test_storage_manage
	$(run_isolated)

# Each storage test gets a fresh working directory, even under make -j.
define run_isolated
	@set -e; for test in $^; do \
		directory=$$(mktemp -d); \
		(trap 'rm -rf "$$directory"' EXIT; cd "$$directory" && "$(CURDIR)/$$test"); \
	done
endef

test-week4: build/test_commands_groups build/test_w4_groups
	$(run_isolated)

test-storage3: build/test_storage3_c1_storage build/test_storage3_c2_commands build/test_storage3_c3_workflow
	$(run_isolated)

test: test-week4 test-auth test-groups test-storage test-transfer test-week3 test-e2e

test-auth: build/test_auth
	./build/test_auth

test-groups: $(GROUP_TESTS)
	@set -e; for test in $^; do "./$$test"; done

test-storage: build/test_storage
	$(run_isolated)

test-transfer: $(TRANSFER_TESTS)
	$(run_isolated)

test-connection: all
	python3 -B tests/test_connection.py

test-e2e: test-connection
	python3 -B tests/test_e2e.py
	python3 -B tests/test_w3_e2e.py
	python3 -B tests/test_w4_e2e.py $(W4_FLAGS)

clean:
	rm -rf build

.PHONY: test-extra test-c coverage load-test
test: test-extra
test-c: test-week4 test-auth test-groups test-storage test-transfer test-week3 test-storage3 test-extra
test-extra: build/check_client build/check_io build/check_disk | test-restore
	$(run_isolated)

build/check_client: tests/check_client.c client/main.c $(NET) $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(NET) -pthread -o $@

build/check_server: tests/check_server.c $(SERVER) $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DSYNCSPACE_STORAGE_W4 -DSYNCSPACE_PERSISTENT $< $(filter-out server/main.c,$(SERVER)) -pthread -lsqlite3 -o $@

build/check_io: tests/check_io.c $(TRANSFER) $(STORAGE) $(NET) tests/mocks/mock_groups.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(filter %.c,$^) -pthread -o $@

build/check_disk: tests/check_disk.c server/storage.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) $< -o $@

coverage:
	python3 -B tests/coverage_report.py

load-test: all
	python3 -B tests/load_test.py

.PHONY: test-restore
test-restore: build/check_server
	@set -e; d=$$(mktemp -d); trap 'rm -rf "$$d"' EXIT; cd "$$d"; \
	"$(CURDIR)/build/check_server"; "$(CURDIR)/build/check_server" restore; \
	"$(CURDIR)/build/check_server" address; "$(CURDIR)/build/check_server" invalid
