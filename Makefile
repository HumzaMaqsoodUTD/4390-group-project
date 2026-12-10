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


.PHONY: test-demo package-demo
test-demo: all
	python3 tools/test_final_demo.py --network

package-demo:
	python3 tools/package_demo.py
