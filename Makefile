CC      ?= gcc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Wpedantic
TARGET   = test_runner

.PHONY: all test clean

all: test

$(TARGET): allocator.c test.c allocator.h
	$(CC) $(CFLAGS) -o $(TARGET) allocator.c test.c

test: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET)
