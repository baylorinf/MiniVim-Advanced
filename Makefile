# 默认输出名遵循 ACMOJ 要求；本地可使用 make TARGET=MiniVim 自定义名称。
TARGET := code
BUILD_DIR ?= build
CXX ?= g++
CPPFLAGS ?=
CXXFLAGS ?= -std=c++17 -O2 -g -Wall -Wextra -Wpedantic
LDFLAGS ?=
LDLIBS ?=
PYTHON ?= python3
# 为空时使用本项目的轻量 PTY 驱动；指定路径时直接调用官方 vtemu。
VTEMU ?=

SOURCES := $(wildcard src/*.cpp)
HEADERS := $(wildcard src/*.hpp)
OBJECTS := $(SOURCES:src/%.cpp=$(BUILD_DIR)/%.o)

.PHONY: all clean test test-unit test-basic test-smoke test-driver test-vtemu sanitize

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(LDFLAGS) $(OBJECTS) $(LDLIBS) -o $(TARGET)

$(BUILD_DIR)/%.o: src/%.cpp $(HEADERS) Makefile | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# 单元测试不链接 Terminal，因此无需真实终端，也可单独在 MinGW 上编译。
CORE_SOURCES := src/Buffer.cpp src/Window.cpp src/Command.cpp src/Renderer.cpp src/Motion.cpp
$(BUILD_DIR)/core_tests: test/unit/core_tests.cpp $(CORE_SOURCES) $(HEADERS) Makefile | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -Isrc $< $(CORE_SOURCES) $(LDFLAGS) $(LDLIBS) -o $@

test-unit: $(BUILD_DIR)/core_tests
	./$(BUILD_DIR)/core_tests

test-basic: $(TARGET)
	$(PYTHON) test/run_basic.py --binary ./$(TARGET) $(if $(VTEMU),--vtemu "$(VTEMU)")

test-smoke: $(TARGET)
	$(PYTHON) test/smoke_tests.py --binary ./$(TARGET)

# 模拟器自身也需要测试，不能只依靠它来证明 Renderer 的 ANSI 输出正确。
test-driver:
	$(PYTHON) test/driver_tests.py

# 可选的独立验证入口：不自动联网安装；默认使用本项目 .tools 中已构建的官方工具。
# 显式传入 VTEMU 时也能使用其他安装路径；官方 Basic 与显示边界两组均须通过。
test-vtemu: $(TARGET)
	$(PYTHON) test/run_basic.py --binary ./$(TARGET) --vtemu "$(if $(VTEMU),$(VTEMU),.tools/vtemu/bin/vtemu)"
	$(PYTHON) test/vtemu_edge_tests.py --binary ./$(TARGET) --vtemu "$(if $(VTEMU),$(VTEMU),.tools/vtemu/bin/vtemu)"

test: test-unit test-basic test-smoke test-driver

# 使用独立输出文件，避免把 sanitizer 编译产物混入普通构建。
sanitize: | $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) -std=c++17 -O1 -g -Wall -Wextra -Wpedantic -fsanitize=address,undefined -fno-omit-frame-pointer -Isrc test/unit/core_tests.cpp $(CORE_SOURCES) -o $(BUILD_DIR)/core_tests_sanitize
	./$(BUILD_DIR)/core_tests_sanitize

-include $(OBJECTS:.o=.d)

clean:
	rm -rf $(BUILD_DIR) $(TARGET)
