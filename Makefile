CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -D_POSIX_C_SOURCE=200809L

GTK_CFLAGS := $(shell pkg-config --cflags gtk+-3.0)
GTK_LIBS := $(shell pkg-config --libs gtk+-3.0)

BUILD := build
CORE := json line sim report
CORE_OBJS := $(CORE:%=$(BUILD)/%.o)

all: $(BUILD)/railsim $(BUILD)/railview

$(BUILD)/railsim: $(BUILD)/railsim.o $(CORE_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ -lm

$(BUILD)/railview: $(BUILD)/railview.o $(BUILD)/render.o $(CORE_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(GTK_LIBS) -lm

$(BUILD)/test_sim: $(BUILD)/test_sim.o $(CORE_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ -lm

$(BUILD)/railview.o $(BUILD)/render.o: CFLAGS += $(GTK_CFLAGS)

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BUILD)/%.o: tests/%.c | $(BUILD)
	$(CC) $(CFLAGS) -Isrc -MMD -MP -c -o $@ $<

$(BUILD):
	mkdir -p $@

# Simulator and command-line checks; needs no display.
test: $(BUILD)/test_sim $(BUILD)/railsim
	$(BUILD)/test_sim
	tests/cli.sh

# Drives the viewer on a throwaway X display.
test-gui: $(BUILD)/railview
	tests/viewer.sh

clean:
	rm -rf $(BUILD)

.PHONY: all test test-gui clean

-include $(wildcard $(BUILD)/*.d)
