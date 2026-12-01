.DEFAULT_GOAL := all
CXX ?= g++
CC ?= gcc
CPPFLAGS ?=
CXXFLAGS ?= -std=c++20 -O3 -march=native -DNDEBUG -Wall -Wextra -Wno-unused-parameter
CFLAGS ?= -std=c11 -O3 -march=native -DNDEBUG -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
LDFLAGS ?= -pthread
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
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

perft: $(CORE_OBJ) $(BUILD_DIR)/perft.o
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

$(BUILD_DIR)/build-flags: FORCE
	@mkdir -p $(BUILD_DIR)
	@printf '%s\n' '$(CXX) $(CC) $(CPPFLAGS) $(CXXFLAGS) $(CFLAGS) $(LDFLAGS)' > $@.tmp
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

trainer: $(BUILD_DIR)/trainer
$(BUILD_DIR)/trainer: tools/nnue/trainer.cpp $(BUILD_DIR)/build-flags
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fopenmp -o $@ $<

$(BUILD_DIR)/trainer-gradient: tests/trainer_gradient.cpp tools/nnue/trainer.cpp $(BUILD_DIR)/build-flags
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fopenmp -o $@ $<

$(BUILD_DIR)/trainer-inference: tests/trainer_inference.cpp tools/nnue/trainer.cpp $(CORE_OBJ) $(BUILD_DIR)/eval.o $(BUILD_DIR)/nnue.o
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fopenmp -o $@ $< $(CORE_OBJ) $(BUILD_DIR)/eval.o $(BUILD_DIR)/nnue.o $(LDFLAGS)

$(BUILD_DIR)/research-regressions: tests/research_regressions.cpp $(TEST_OBJ)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc -o $@ $^ $(LDFLAGS)

$(BUILD_DIR)/network-loading: tests/network_loading.cpp $(CORE_OBJ) $(BUILD_DIR)/eval.o $(BUILD_DIR)/nnue.o
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc -o $@ $^ $(LDFLAGS)

check: perft $(BUILD_DIR)/trainer-gradient $(BUILD_DIR)/trainer-inference $(BUILD_DIR)/research-regressions $(BUILD_DIR)/network-loading
	./perft
	./$(BUILD_DIR)/trainer-gradient
	./$(BUILD_DIR)/trainer-inference $(BUILD_DIR)/test-network.bin
	./$(BUILD_DIR)/research-regressions $(BUILD_DIR)/test-network.bin
	./$(BUILD_DIR)/network-loading $(BUILD_DIR)/test-network.bin $(BUILD_DIR)/invalid-network.bin
	@rm -f $(BUILD_DIR)/test-network.bin

debug:
	$(MAKE) BUILD_DIR=build-debug ENGINE=lixian-debug CXXFLAGS='-std=c++20 -O1 -g -march=native -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined' CFLAGS='-std=c11 -O1 -g -fsanitize=address,undefined' LDFLAGS='-pthread -fsanitize=address,undefined'

clean:
	rm -rf $(BUILD_DIR) $(ENGINE) perft

-include $(ENGINE_OBJ:.o=.d) $(BUILD_DIR)/perft.d
.PHONY: all perft trainer check clean debug FORCE
