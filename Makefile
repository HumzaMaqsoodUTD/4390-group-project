.PHONY: all clean test

all:
	$(MAKE) -C peer
	$(MAKE) -C tracker

clean:
	$(MAKE) -C peer clean
	$(MAKE) -C tracker clean

test:
	$(MAKE) -C peer test
	$(MAKE) -C tracker test

