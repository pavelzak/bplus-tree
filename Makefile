CXX      = g++
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -g
LDFLAGS  =

TARGET   = test_bplus
SRCS     = test_bplus.cpp

.PHONY: all clean run

all: $(TARGET)

$(TARGET): $(SRCS) bplus_tree.h
	$(CXX) $(CXXFLAGS) $(SRCS) -o $(TARGET) $(LDFLAGS)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET)
