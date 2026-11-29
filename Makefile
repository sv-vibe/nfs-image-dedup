CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic

build/nfs-image-dedup: src/main.cpp Makefile
	mkdir -p build
	$(CXX) -std=c++11 $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
