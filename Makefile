CC ?= cc

COMMON_CFLAGS := -std=c17 -O2 \
	-Wall -Wextra -Wpedantic \
	-Wconversion -Wshadow -Wformat=2 \
	-Wundef -Wwrite-strings \
	-fstack-protector-strong \
	-D_FORTIFY_SOURCE=3 \
	-fPIE

MAIN_CFLAGS := $(COMMON_CFLAGS) \
	-Wstrict-prototypes \
	-Wmissing-prototypes \
	-Werror

LDFLAGS := -Wl,-z,relro,-z,now -pie

READLINE_CFLAGS := $(shell pkg-config --cflags readline 2>/dev/null)
READLINE_LIBS := $(shell pkg-config --libs readline 2>/dev/null)

ifneq ($(strip $(READLINE_LIBS)),)
MAIN_CPPFLAGS := -DHAVE_READLINE $(READLINE_CFLAGS)
endif

SRC_DIR := src
TEST_DIR := tests
BIN_DIR := bin

SHELL_BIN := fp
CLIENT := client
SERVER := server
CP := $(BIN_DIR)/cp
MV := $(BIN_DIR)/mv

all: $(SHELL_BIN) $(CP) $(MV) $(CLIENT) $(SERVER)

$(SHELL_BIN): $(SRC_DIR)/main.c
	$(CC) $(MAIN_CPPFLAGS) $(MAIN_CFLAGS) $< -o $@ $(LDFLAGS) $(READLINE_LIBS)

$(CLIENT): $(SRC_DIR)/client.c
	$(CC) $(COMMON_CFLAGS) $< -o $@ $(LDFLAGS)

$(SERVER): $(SRC_DIR)/server.c
	$(CC) $(COMMON_CFLAGS) $< -o $@ $(LDFLAGS)

$(CP): $(SRC_DIR)/cp.c | $(BIN_DIR)
	$(CC) $(COMMON_CFLAGS) $< -o $@ $(LDFLAGS)

$(MV): $(SRC_DIR)/mv.c | $(BIN_DIR)
	$(CC) $(COMMON_CFLAGS) $< -o $@ $(LDFLAGS)

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

test: $(SHELL_BIN) $(CP) $(MV)
	BUDGET_SHELL=$(CURDIR)/$(SHELL_BIN) python3 $(TEST_DIR)/test_shell.py

sanitize: $(CP) $(MV)
	$(CC) $(MAIN_CPPFLAGS) \
		-std=c17 -O1 -g \
		-Wall -Wextra -Wpedantic \
		-Wconversion -Wshadow -Wformat=2 \
		-Wundef -Wwrite-strings \
		-Wstrict-prototypes -Wmissing-prototypes \
		-Werror \
		-fsanitize=address,undefined \
		-fno-omit-frame-pointer \
		$(SRC_DIR)/main.c \
		-o fp_san \
		$(READLINE_LIBS)

	BUDGET_SHELL=$(CURDIR)/fp_san \
	ASAN_OPTIONS=detect_leaks=1 \
	python3 $(TEST_DIR)/test_shell.py

clean:
	rm -f $(SHELL_BIN) $(CLIENT) $(SERVER) fp_san
	rm -rf $(BIN_DIR)

rebuild: clean all

.PHONY: all test sanitize clean rebuild