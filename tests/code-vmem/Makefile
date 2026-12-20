# Host unit test for the portable executable-code arena core.
#
#   make          # build and run
#   make clean
#
# This does not test the RP2350 cache-maintenance callbacks (those run on the
# board in the OS/port integration); it tests allocation/admission, trap-stub
# fill, page-state machine, fault handling, failures and multi-app reuse.

ROOT   := $(abspath ../..)
BUILD  ?= $(ROOT)/build/code-vmem-host
CC     ?= gcc
CFLAGS ?= -O2 -std=gnu11 -Wall -Wextra -Werror \
          -I$(ROOT)/tlb_smmu/include

TEST_BIN := $(BUILD)/test_code_vmem

.PHONY: all test clean
all: test

test: $(TEST_BIN)
	$(TEST_BIN)

$(TEST_BIN): test_code_vmem.c $(ROOT)/tlb_smmu/src/code_vmem.c \
             $(ROOT)/tlb_smmu/include/tlb_smmu/code_vmem.h
	mkdir -p $(BUILD)
	$(CC) $(CFLAGS) test_code_vmem.c $(ROOT)/tlb_smmu/src/code_vmem.c -o $@

clean:
	rm -rf $(BUILD)
