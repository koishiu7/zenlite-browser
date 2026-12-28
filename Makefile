CXX      := g++
TARGET   := zenlite
TEST_BIN := zenlite_tests
SRCS     := src/main.cpp src/memory_monitor.cpp core/storage.cpp core/memory_policy.cpp src/password_vault.cpp src/browser_window.cpp
OBJS     := $(SRCS:.cpp=.o)

PKGS     := gtk4 webkitgtk-6.0 libcrypto
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter -Icore -Isrc $(shell pkg-config --cflags $(PKGS))
LDFLAGS  := $(shell pkg-config --libs $(PKGS))

CRYPTO_CFLAGS := $(shell pkg-config --cflags libcrypto)
CRYPTO_LIBS   := $(shell pkg-config --libs libcrypto)

.PHONY: all test clean run

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

src/%.o: src/%.cpp src/*.hpp core/*.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

core/%.o: core/%.cpp core/*.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(TEST_BIN): tests/test_core.cpp core/storage.cpp core/memory_policy.cpp src/password_vault.cpp core/*.hpp src/password_vault.hpp
	$(CXX) -std=c++20 -O2 -Wall -Wextra -Icore -Isrc $(CRYPTO_CFLAGS) -o $@ tests/test_core.cpp core/storage.cpp core/memory_policy.cpp src/password_vault.cpp $(CRYPTO_LIBS)

test: $(TEST_BIN)
	./$(TEST_BIN)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET) $(TEST_BIN)
