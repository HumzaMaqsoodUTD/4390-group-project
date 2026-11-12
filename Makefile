.PHONY: all clean test

all:
	$(MAKE) -C tracker
	$(MAKE) -C peer

clean:
	$(MAKE) -C tracker clean
	$(MAKE) -C peer clean

test:
	$(MAKE) -C tracker test
	$(MAKE) -C peer test
	$(MAKE) -C tracker test-integration

