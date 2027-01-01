CXX ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -Wpedantic
PREFIX ?= /usr/local
VERSION ?= 0.1.0
BUILD := build

.PHONY: all test install deb clean

all: $(BUILD)/cz-minicam

$(BUILD)/cz-minicam: cz-minicam.cpp cz-minicam-core.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ cz-minicam.cpp

$(BUILD)/cz-minicam-host: tests/cz-minicam-host.cpp cz-minicam-core.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ tests/cz-minicam-host.cpp

test: $(BUILD)/cz-minicam-host
	./$(BUILD)/cz-minicam-host

install: all
	install -D -m 0755 $(BUILD)/cz-minicam $(DESTDIR)$(PREFIX)/bin/cz-minicam

deb: all
	VERSION=$(VERSION) ARCH=$(ARCH) ./package-deb.sh

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD)
