CXX      := g++
CXXFLAGS := -std=c++20 -O3 -Wall -Wextra -Wpedantic
LDFLAGS  := -lsqlite3 -lreadline

PREFIX   := $(HOME)/.local
BINDIR   := $(PREFIX)/bin

TARGET   := build/ecdict
SRCS     := src/main.cpp src/kaikki.cpp
HDRS     := src/kaikki.hpp src/style.hpp

.PHONY: all install install-db install-ecdict install-kaikki install-all uninstall clean

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ $(SRCS) $(LDFLAGS)

install: $(TARGET)
	@mkdir -p $(BINDIR)
	install -m 755 $(TARGET) $(BINDIR)/ecdict
	ln -sf ecdict $(BINDIR)/dic

install-db:
	./scripts/install_db.sh

install-ecdict:
	./scripts/install_db.sh --ecdict-only

install-kaikki:
	./scripts/install_db.sh --kaikki-only

install-all: install install-db

uninstall:
	rm -f $(BINDIR)/ecdict $(BINDIR)/dic

clean:
	rm -rf build
