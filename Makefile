CXX      := g++
TARGET   := zenlite
TEST_BIN := zenlite_tests
SRCS     := src/main.cpp src/memory_monitor.cpp src/storage.cpp src/password_vault.cpp src/browser_window.cpp
OBJS     := $(SRCS:.cpp=.o)

PKGS     := gtk4 webkitgtk-6.0 libcrypto
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter $(shell pkg-config --cflags $(PKGS))
LDFLAGS  := $(shell pkg-config --libs $(PKGS))

CRYPTO_CFLAGS := $(shell pkg-config --cflags libcrypto)
CRYPTO_LIBS   := $(shell pkg-config --libs libcrypto)

.PHONY: all test clean run

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

src/%.o: src/%.cpp src/*.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(TEST_BIN): tests/test_core.cpp src/storage.cpp src/password_vault.cpp src/utils.hpp src/storage.hpp src/password_vault.hpp
	$(CXX) -std=c++20 -O2 -Wall -Wextra $(CRYPTO_CFLAGS) -o $@ tests/test_core.cpp src/storage.cpp src/password_vault.cpp $(CRYPTO_LIBS)

test: $(TEST_BIN)
	./$(TEST_BIN)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET) $(TEST_BIN)
