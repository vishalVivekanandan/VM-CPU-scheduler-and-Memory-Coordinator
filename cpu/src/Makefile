all: compile

compile:
	gcc -O2 -g -Wall vcpu_scheduler.c -o vcpu_scheduler \
		$(shell pkg-config --cflags --libs libvirt) -lm

clean:
	rm -f vcpu_scheduler
