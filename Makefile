CXX      := g++
VERSION  := 0.4.0
REPO     := mrKyrik/yt-cpp
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Isrc -DYT_CPP_VERSION=\"$(VERSION)\" -DYT_CPP_REPO=\"$(REPO)\"
LDFLAGS  := -lws2_32 -lwinhttp -lwindowscodecs -lole32 -lgdi32 -lwinmm -lbcrypt -lshell32
TARGET   := yt-cpp.exe

SRCS := $(wildcard src/*.cpp)
OBJS := $(SRCS:.cpp=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(OBJS) -o $@ $(LDFLAGS)

src/%.o: src/%.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
