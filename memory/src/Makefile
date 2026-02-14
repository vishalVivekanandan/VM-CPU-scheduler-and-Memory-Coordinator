all: compile

compile:
	gcc -O2 -g -Wall memory_coordinator.c -o memory_coordinator \
		$(shell pkg-config --cflags --libs libvirt) -lm

clean:
	rm -f memory_coordinator
