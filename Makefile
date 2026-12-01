# SmartQueue Online - Makefile
#   make            build the server (./smartqueue)
#   make test       unit tests + end-to-end API/WebSocket test
#   make valgrind   unit tests and the live server under Valgrind
#   make asan       same tests built with AddressSanitizer + UBSan
#   make docker     build the Docker image

CC       ?= gcc
BUILD    ?= build
OPT      ?= -O2
SAN      ?=
CFLAGS   = -std=c99 -D_XOPEN_SOURCE=700 -Wall -Wextra -Werror -pedantic \
           $(OPT) -g $(SAN) -Iinclude -I$(BUILD) -Ithird_party/cjson \
           -Ithird_party/civetweb
# Third-party code is compiled with its own flags (warnings are not ours).
TP_CFLAGS = -std=gnu99 $(OPT) -g $(SAN) -w -DNO_SSL -DNO_CGI -DUSE_WEBSOCKET \
           -Ithird_party/civetweb -Ithird_party/cjson
LDFLAGS  = $(SAN)
LDLIBS   = -lsqlite3 -lsodium -lpthread -ldl -lm

CORE_OBJ = $(BUILD)/ticket.o $(BUILD)/queue.o $(BUILD)/search.o $(BUILD)/avl.o \
           $(BUILD)/db.o $(BUILD)/service.o $(BUILD)/fileio.o
APP_OBJ  = $(CORE_OBJ) $(BUILD)/auth.o $(BUILD)/notify.o $(BUILD)/routes.o \
           $(BUILD)/main.o $(BUILD)/civetweb.o $(BUILD)/cJSON.o
BIN      = smartqueue
TESTS    = $(BUILD)/test_queue $(BUILD)/test_db $(BUILD)/test_fileio

PYTHON  ?= python3
VALGRIND = valgrind --leak-check=full --show-leak-kinds=definite,indirect \
           --errors-for-leak-kinds=definite,indirect --error-exitcode=99 -q

.PHONY: all test unit e2e valgrind asan clean docker

all: $(BIN)

$(BIN): $(APP_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD):
	mkdir -p $(BUILD)

# schema.sql is embedded in the binary: no runtime dependency on the file.
$(BUILD)/schema_sql.h: schema.sql | $(BUILD)
	{ echo 'static const char SCHEMA_SQL[] ='; \
	  sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' $<; \
	  echo ';'; } > $@

$(BUILD)/db.o: $(BUILD)/schema_sql.h

$(BUILD)/%.o: src/%.c include/*.h | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/civetweb.o: third_party/civetweb/civetweb.c | $(BUILD)
	$(CC) $(TP_CFLAGS) -c -o $@ $<

$(BUILD)/cJSON.o: third_party/cjson/cJSON.c | $(BUILD)
	$(CC) $(TP_CFLAGS) -c -o $@ $<

$(BUILD)/test_%.o: tests/test_%.c tests/test_util.h include/*.h | $(BUILD)
	$(CC) $(CFLAGS) -Itests -c -o $@ $<

$(BUILD)/test_queue: $(BUILD)/test_queue.o $(BUILD)/ticket.o $(BUILD)/queue.o \
                     $(BUILD)/search.o $(BUILD)/avl.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/test_db: $(BUILD)/test_db.o $(CORE_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/test_fileio: $(BUILD)/test_fileio.o $(BUILD)/fileio.o $(BUILD)/ticket.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

unit: $(TESTS)
	$(BUILD)/test_queue
	$(BUILD)/test_db
	$(BUILD)/test_fileio

e2e: $(BIN)
	$(PYTHON) tests/e2e.py --server ./$(BIN)

test: unit e2e

valgrind: $(TESTS) $(BIN)
	$(VALGRIND) $(BUILD)/test_queue
	$(VALGRIND) $(BUILD)/test_db
	$(VALGRIND) $(BUILD)/test_fileio
	$(PYTHON) tests/e2e.py --server ./$(BIN) --wrapper "$(VALGRIND)"

asan:
	$(MAKE) BUILD=build-asan BIN=smartqueue-asan OPT=-O1 \
	  SAN="-fsanitize=address,undefined -fno-omit-frame-pointer" \
	  unit e2e

docker:
	docker build -t smartqueue .

clean:
	rm -rf build build-asan smartqueue smartqueue-asan
