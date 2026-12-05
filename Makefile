CC = cc
CFLAGS = -Wall -Wextra -O2
LDFLAGS = -lncurses
TARGET = p2p_chat
SRCS = main.c protocol.c

all: $(TARGET)

$(TARGET): $(SRCS)
	$(CC) $(CFLAGS) -o $(TARGET) $(SRCS) $(LDFLAGS)

clean:
	rm -f $(TARGET)
