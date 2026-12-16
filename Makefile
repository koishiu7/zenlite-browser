CXX      := g++
TARGET   := zenlite
SRCS     := src/main.cpp src/memory_monitor.cpp src/storage.cpp src/password_vault.cpp src/browser_window.cpp
OBJS     := $(SRCS:.cpp=.o)

PKGS     := gtk4 webkitgtk-6.0 libcrypto
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Wno-unused-parameter $(shell pkg-config --cflags $(PKGS))
LDFLAGS  := $(shell pkg-config --libs $(PKGS))

.PHONY: all clean run

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

src/%.o: src/%.cpp src/*.hpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(OBJS) $(TARGET)
