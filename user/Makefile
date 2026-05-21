CC      ?= gcc
CFLAGS  := -Wall -Wextra -O2
TARGET  := simplefs_tool

all: $(TARGET)

$(TARGET): simplefs_tool.c ../simplefs.h
	$(CC) $(CFLAGS) -o $@ simplefs_tool.c

clean:
	rm -f $(TARGET)