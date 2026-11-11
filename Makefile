.PHONY: all clean test

all:
	$(MAKE) -C peer

clean:
	$(MAKE) -C peer clean

test:
	$(MAKE) -C peer test

