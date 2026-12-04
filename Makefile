.DEFAULT_GOAL := all
CXX ?= g++
CC ?= gcc
CPPFLAGS ?=
ARCHFLAGS ?= -march=x86-64 -mavx2 -mfma -mpopcnt -mbmi
CXXFLAGS ?= -std=c++20 -O3 $(ARCHFLAGS) -flto=auto -DNDEBUG -Wall -Wextra -Wno-unused-parameter
CFLAGS ?= -std=c11 -O3 $(ARCHFLAGS) -DNDEBUG -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
LDLIBS ?= -pthread
BUILD_DIR ?= build
ENGINE ?= lixian
FATHOM_INC = -Isrc/third_party/fathom

CORE_SRC = src/bitboard.cpp src/position.cpp src/movegen.cpp
CORE_OBJ = $(CORE_SRC:src/%.cpp=$(BUILD_DIR)/%.o)
C_SRC = src/third_party/fathom/tbprobe.c
ENGINE_SRC = $(CORE_SRC) src/eval.cpp src/nnue.cpp src/search.cpp src/book.cpp src/tbprobe_glue.cpp src/uci.cpp src/third_party/fathom/tb_glue.cpp
ENGINE_OBJ = $(ENGINE_SRC:src/%.cpp=$(BUILD_DIR)/%.o) $(C_SRC:src/%.c=$(BUILD_DIR)/%.o)
TEST_OBJ = $(filter-out $(BUILD_DIR)/uci.o $(BUILD_DIR)/book.o,$(ENGINE_OBJ))

all: $(ENGINE)

$(ENGINE): $(ENGINE_OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDLIBS)

perft: $(CORE_OBJ) $(BUILD_DIR)/perft.o
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD_DIR)/build-flags: FORCE
	@mkdir -p $(BUILD_DIR)
	@printf '%s\n' '$(CXX) $(CC) $(CPPFLAGS) $(CXXFLAGS) $(CFLAGS) $(LDLIBS)' > $@.tmp
	@cmp -s $@ $@.tmp || cp $@.tmp $@
	@rm -f $@.tmp

$(BUILD_DIR)/%.o: src/%.cpp $(BUILD_DIR)/build-flags
	@mkdir -p $(dir $@)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $(FATHOM_INC) -c -o $@ $<

$(BUILD_DIR)/%.o: src/%.c $(BUILD_DIR)/build-flags
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP $(FATHOM_INC) -c -o $@ $<

$(BUILD_DIR)/%.o: tests/%.cpp $(BUILD_DIR)/build-flags
	@mkdir -p $(dir $@)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP $(FATHOM_INC) -Isrc -c -o $@ $<

trainer-v3: $(BUILD_DIR)/trainer-v3
$(BUILD_DIR)/trainer-v3: tools/nnue/trainer_v3.cpp $(BUILD_DIR)/build-flags
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fopenmp -o $@ $< $(LDLIBS)

datagen-v2: $(BUILD_DIR)/datagen-v2
$(BUILD_DIR)/datagen-v2: tools/nnue/datagen_v2.cpp $(TEST_OBJ)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc -o $@ $^ $(LDLIBS)

verify-quant: $(BUILD_DIR)/verify-quant
$(BUILD_DIR)/verify-quant: tools/nnue/verify_quant_gate.cpp $(CORE_OBJ) $(BUILD_DIR)/eval.o $(BUILD_DIR)/nnue.o
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc -o $@ $^ $(LDLIBS)

$(BUILD_DIR)/v2-tests: tests/v2_tests.cpp $(TEST_OBJ)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc -o $@ $^ $(LDLIBS)

check: perft $(BUILD_DIR)/v2-tests
	./perft
	./$(BUILD_DIR)/v2-tests

debug:
	$(MAKE) BUILD_DIR=build-debug ENGINE=lixian-debug CXXFLAGS='-std=c++20 -O1 -g $(ARCHFLAGS) -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined' CFLAGS='-std=c11 -O1 -g -fsanitize=address,undefined' LDLIBS='-pthread -fsanitize=address,undefined'

clean:
	rm -rf $(BUILD_DIR) $(ENGINE) perft

-include $(ENGINE_OBJ:.o=.d) $(BUILD_DIR)/perft.d
.PHONY: all perft trainer-v3 datagen-v2 verify-quant check clean debug FORCE
