CC = clang
CFLAGS = -O2 -Wall -fobjc-arc
FRAMEWORKS = -framework Foundation -framework AppKit -framework CoreGraphics

all: orchard-guest-agent

orchard-guest-agent: orchard_guest_agent.m
	$(CC) $(CFLAGS) orchard_guest_agent.m -o orchard-guest-agent $(FRAMEWORKS)

clean:
	rm -f orchard-guest-agent
