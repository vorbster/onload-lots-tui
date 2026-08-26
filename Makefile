CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic
CPPFLAGS += -Isrc
LDFLAGS +=
LDLIBS += -lncursesw

PREFIX ?= /usr/local
BIN := onload-lots-tui
SRC := src/main.cpp src/parser.cpp src/collector.cpp src/tui.cpp
OBJ := $(SRC:.cpp=.o)

.PHONY: all clean test install

all: $(BIN)

$(BIN): $(OBJ)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

src/%.o: src/%.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c -o $@ $<

src/main.o: src/main.cpp src/collector.hpp src/parser.hpp src/tui.hpp src/model.hpp src/stat_docs.hpp
src/parser.o: src/parser.cpp src/parser.hpp src/model.hpp
src/collector.o: src/collector.cpp src/collector.hpp src/model.hpp
src/tui.o: src/tui.cpp src/tui.hpp src/collector.hpp src/parser.hpp src/model.hpp src/stat_docs.hpp

test: $(BIN)
	./$(BIN) --self-test --file testdata/lots.sample
	./$(BIN) --self-test --file testdata/lots.tcp.sample
	./$(BIN) --once --file testdata/lots.sample
	./$(BIN) --once --file testdata/lots.tcp.sample

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)

clean:
	rm -f $(BIN) $(OBJ)
