CC = gcc
CFLAGS = -Wall -Wextra -std=c11 -g
TARGET = auction_server
SERVER_SRC = server.c client_handler.c user.c room.c item.c history.c logger.c
TEST_SRC = tests/test_core.c client_handler.c user.c room.c item.c history.c
TEST_BIN = tests/test_core
SEND_TEST_BIN = tests/test_send
SERVER_TEST_OBJ = tests/server_test.o
COVERAGE_BIN = tests/test_core_cov

all: $(TARGET) client

$(TARGET): $(SERVER_SRC) common.h client_handler.h user.h room.h item.h history.h logger.h
	$(CC) $(CFLAGS) $(SERVER_SRC) -o $(TARGET)

client: client.c
	$(CC) $(CFLAGS) client.c -o client

$(TEST_BIN): $(TEST_SRC) common.h client_handler.h user.h room.h item.h history.h logger.h
	$(CC) $(CFLAGS) -I. -DBID_IDLE_MS=80LL -DBID_CALL_INTERVAL_MS=80LL -DAUCTION_STOP_MS=100LL $(TEST_SRC) -o $(TEST_BIN)

$(SERVER_TEST_OBJ): server.c common.h client_handler.h user.h room.h item.h history.h logger.h
	$(CC) $(CFLAGS) -Dmain=auction_server_main -c server.c -o $(SERVER_TEST_OBJ)

$(SEND_TEST_BIN): tests/test_send.c $(SERVER_TEST_OBJ) $(SERVER_SRC) common.h
	$(CC) $(CFLAGS) -I. tests/test_send.c $(SERVER_TEST_OBJ) client_handler.c user.c room.c item.c history.c logger.c -o $(SEND_TEST_BIN)

test: $(TEST_BIN) $(SEND_TEST_BIN)
	@cd tests && rm -f users.db users.db.tmp auction_history.db auction_server.log && ./test_core && ./test_send

$(COVERAGE_BIN): $(TEST_SRC) common.h client_handler.h user.h room.h item.h history.h logger.h
	$(CC) $(CFLAGS) --coverage -I. -DBID_IDLE_MS=80LL -DBID_CALL_INTERVAL_MS=80LL -DAUCTION_STOP_MS=100LL $(TEST_SRC) -o $(COVERAGE_BIN)

coverage: clean-coverage $(COVERAGE_BIN)
	@cd tests && rm -f users.db users.db.tmp auction_history.db && ./test_core_cov
	@gcov -b -c tests/test_core_cov-test_core.gcno tests/test_core_cov-client_handler.gcno tests/test_core_cov-user.gcno tests/test_core_cov-room.gcno tests/test_core_cov-item.gcno tests/test_core_cov-history.gcno

load-test:
	python3 tests/load_test.py --clients 50

clean-coverage:
	rm -f *.gcda *.gcno *.gcov tests/*.gcda tests/*.gcno tests/*.gcov $(COVERAGE_BIN)

clean:
	rm -f $(TARGET) client $(TEST_BIN) $(SEND_TEST_BIN) $(SERVER_TEST_OBJ) $(COVERAGE_BIN)

.PHONY: all clean test coverage clean-coverage load-test
