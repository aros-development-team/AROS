# Copyright (C) 2026, The AROS Development Team. All rights reserved.
#
# Host build and checks of the m68kjit engine
# (workbench/libs/m68kjit), with the code generator of the host's
# processor from arch/<cpu>-all/m68kjit: AArch64 (macOS or Linux), x86_64 or
# riscv64 (Linux). The checks run the code it generates. ARCH chooses
# another code generator, for a cross build run under an emulator; on any
# other processor the generic one runs nothing and the checks say so.
# README.md says what the checks are and what a run of this Makefile gave.

CC     ?= cc
CXX    ?= c++
PYTHON ?= python3
BUILD  ?= build
ENGINE ?= ../../../../workbench/libs/m68kjit
ARCH   ?= $(shell uname -m | sed -e 's/^arm64$$/aarch64/' -e 's/^amd64$$/x86_64/')
BACKEND_DIR = $(firstword $(wildcard ../../../../arch/$(ARCH)-all/m68kjit) $(ENGINE))

COMMON  = -std=c99 -Wall -Wextra -Wno-unused-parameter -Werror -g
M68KEMU ?= ../../../../rom/m68kemu
# the host can run the code the translator writes: an AArch64 Mac or Linux
DEFS    = -DM68KJIT_TEST_SEAMS -DM68KJIT_PLAT_RUNS=1 -I include -I $(ENGINE) -I $(M68KEMU)
SAN     = -fsanitize=address,undefined -fno-sanitize-recover=undefined
ASANFL  = $(COMMON) -O1 -fno-omit-frame-pointer $(SAN) $(DEFS)
O2FL    = $(COMMON) -O2 $(DEFS)
# the comparison with Moira is C++, as Moira is; Moira's own warnings are not this directory's
CXXFL   = -std=c++20 -O2 -g -w $(DEFS) -I $(M68KEMU)/Moira

HEADERS = $(M68KEMU)/m68kemu_engine.h $(ENGINE)/m68kjit_intern.h $(ENGINE)/m68kjit_platform.h \
          $(ENGINE)/m68kjit_backend.h include/exec/types.h
NAMES   = m68kjit_engine m68kjit_translate m68kjit_backend m68kjit_platform_host m68kjit_host_tests
ENGINE_NAMES = m68kjit_engine m68kjit_translate m68kjit_backend m68kjit_platform_host
# how many instructions "make check" compares with Moira
COMPARE ?= 2000000

# The AArch64 code generator keeps a temporary in x18, which is an ordinary
# caller-saved register in the AROS ABI. Darwin does not keep x18 across a
# context switch: what translated code leaves there is lost when its thread
# is preempted. So on a Mac these checks build the code generator from a
# copy with that one temporary in x23, a register the trampolines save and
# the code generator does not use. Elsewhere they build the file as it is.
ifeq ($(shell uname -s)-$(ARCH),Darwin-aarch64)
BACKEND = $(BUILD)/darwin/m68kjit_backend.c
$(BACKEND): $(BACKEND_DIR)/m68kjit_backend.c
	@mkdir -p $(@D)
	sed -e 's/^#define R_SRC     18 /#define R_SRC     23 /' $< > $@
	grep -q '^#define R_SRC     23 ' $@
else
BACKEND = $(BACKEND_DIR)/m68kjit_backend.c
endif

vpath %.c $(ENGINE) .

.PHONY: check-sweep
.PHONY: all check check-fpu-fmove check-fpu-round check-fpu-arith check-fpu-muldiv check-fpu-cond \
        check-fpu-fmovem check-fpu-misc check-fpu-trans check-fpu-trig check-fpu-exc clean

all: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests $(BUILD)/o2/m68kjit_moira_compare

$(BUILD)/asan/m68kjit_backend.o: $(BACKEND) $(HEADERS) $(wildcard $(ENGINE)/m68kjit_vemit.c)
	@mkdir -p $(@D)
	$(CC) $(ASANFL) -c $< -o $@

$(BUILD)/o2/m68kjit_backend.o: $(BACKEND) $(HEADERS) $(wildcard $(ENGINE)/m68kjit_vemit.c)
	@mkdir -p $(@D)
	$(CC) $(O2FL) -c $< -o $@

$(BUILD)/asan/%.o: %.c $(HEADERS)
	@mkdir -p $(@D)
	$(CC) $(ASANFL) -c $< -o $@

$(BUILD)/o2/%.o: %.c $(HEADERS)
	@mkdir -p $(@D)
	$(CC) $(O2FL) -c $< -o $@

$(BUILD)/asan/m68kjit_translate.o $(BUILD)/o2/m68kjit_translate.o: \
    $(ENGINE)/m68kjit_fpu_trig_table.h

$(BUILD)/asan/m68kjit_host_tests.o $(BUILD)/o2/m68kjit_host_tests.o: \
    regressions/test_fpu_fmove.c regressions/test_fpu_round.c regressions/test_fpu_arith.c \
    regressions/test_fpu_cond.c regressions/test_fpu_fmovem.c regressions/test_fpu_misc.c regressions/test_fpu_exc.c \
    regressions/test_fpu_delivery.c regressions/test_fpu_trans.c regressions/test_fpu_trig.c

$(BUILD)/o2/m68kjit_moira_compare.o: m68kjit_moira_compare.cpp $(HEADERS)
	@mkdir -p $(@D)
	$(CXX) $(CXXFL) -c $< -o $@

$(BUILD)/asan/m68kjit_host_tests: $(NAMES:%=$(BUILD)/asan/%.o)
	$(CC) $(SAN) -o $@ $^

$(BUILD)/o2/m68kjit_host_tests: $(NAMES:%=$(BUILD)/o2/%.o)
	$(CC) -o $@ $^

$(BUILD)/o2/m68kjit_moira_compare: $(ENGINE_NAMES:%=$(BUILD)/o2/%.o) $(BUILD)/o2/m68kjit_moira_compare.o
	$(CXX) -o $@ $^

check: all check-fpu-round check-fpu-arith check-fpu-muldiv check-fpu-cond check-fpu-fmovem \
       check-fpu-misc check-fpu-trans check-fpu-trig check-fpu-exc
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests
	$(BUILD)/o2/m68kjit_host_tests
	$(BUILD)/o2/m68kjit_moira_compare $(COMPARE)

check-sweep: $(BUILD)/o2/m68kjit_moira_compare
	$(BUILD)/o2/m68kjit_moira_compare --sweep $(SWEEP)

check-fpu-fmove: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-fmove
	$(BUILD)/o2/m68kjit_host_tests --fpu-fmove

$(BUILD)/fpu-round-vectors.txt: regressions/run_fpu_round.py
	@mkdir -p $(@D)
	$(PYTHON) $< --write-vectors $@

check-fpu-round: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests $(BUILD)/fpu-round-vectors.txt
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-round $(BUILD)/fpu-round-vectors.txt
	$(BUILD)/o2/m68kjit_host_tests --fpu-round $(BUILD)/fpu-round-vectors.txt

$(BUILD)/fpu-arith-vectors.txt: regressions/run_fpu_arith.py regressions/run_fpu_round.py
	@mkdir -p $(@D)
	$(PYTHON) -B $< --write-vectors $@

check-fpu-arith: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests $(BUILD)/fpu-arith-vectors.txt
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-arith $(BUILD)/fpu-arith-vectors.txt
	$(BUILD)/o2/m68kjit_host_tests --fpu-arith $(BUILD)/fpu-arith-vectors.txt

$(BUILD)/fpu-muldiv-vectors.txt: regressions/run_fpu_muldiv.py regressions/run_fpu_arith.py regressions/run_fpu_round.py
	@mkdir -p $(@D)
	$(PYTHON) -B $< --write-vectors $@

check-fpu-muldiv: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests $(BUILD)/fpu-muldiv-vectors.txt
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-muldiv $(BUILD)/fpu-muldiv-vectors.txt
	$(BUILD)/o2/m68kjit_host_tests --fpu-muldiv $(BUILD)/fpu-muldiv-vectors.txt

$(BUILD)/fpu-cond-vectors.txt: regressions/run_fpu_cond.py
	@mkdir -p $(@D)
	$(PYTHON) -B $< --write-vectors $@

check-fpu-cond: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests $(BUILD)/fpu-cond-vectors.txt
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-cond $(BUILD)/fpu-cond-vectors.txt
	$(BUILD)/o2/m68kjit_host_tests --fpu-cond $(BUILD)/fpu-cond-vectors.txt

$(BUILD)/fpu-fmovem-vectors.txt: regressions/run_fpu_fmovem.py
	@mkdir -p $(@D)
	$(PYTHON) $< --write-vectors $@

check-fpu-fmovem: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests $(BUILD)/fpu-fmovem-vectors.txt
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-fmovem $(BUILD)/fpu-fmovem-vectors.txt
	$(BUILD)/o2/m68kjit_host_tests --fpu-fmovem $(BUILD)/fpu-fmovem-vectors.txt

$(BUILD)/fpu-misc-vectors.txt: regressions/run_fpu_misc.py regressions/run_fpu_muldiv.py \
                              regressions/run_fpu_arith.py regressions/run_fpu_round.py
	@mkdir -p $(@D)
	$(PYTHON) -B $< --write-vectors $@

check-fpu-misc: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests $(BUILD)/fpu-misc-vectors.txt
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-misc $(BUILD)/fpu-misc-vectors.txt
	$(BUILD)/o2/m68kjit_host_tests --fpu-misc $(BUILD)/fpu-misc-vectors.txt

$(BUILD)/fpu-trans-vectors.txt: regressions/run_fpu_trans.py
	@mkdir -p $(@D)
	$(PYTHON) -B $< --write-vectors $@

check-fpu-trans: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests \
                 $(BUILD)/fpu-trans-vectors.txt
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-trans $(BUILD)/fpu-trans-vectors.txt
	$(BUILD)/o2/m68kjit_host_tests --fpu-trans $(BUILD)/fpu-trans-vectors.txt

$(BUILD)/fpu-trig-vectors.txt: regressions/run_fpu_trig.py regressions/run_fpu_trans.py \
                              regressions/run_fpu_arith.py regressions/run_fpu_muldiv.py \
                              regressions/run_fpu_round.py
	@mkdir -p $(@D)
	$(PYTHON) -B $< --write-vectors $@

check-fpu-trig: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests \
                $(BUILD)/fpu-trig-vectors.txt
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-trig $(BUILD)/fpu-trig-vectors.txt
	$(BUILD)/o2/m68kjit_host_tests --fpu-trig $(BUILD)/fpu-trig-vectors.txt

check-fpu-exc: $(BUILD)/asan/m68kjit_host_tests $(BUILD)/o2/m68kjit_host_tests
	ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:detect_leaks=0 \
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	$(BUILD)/asan/m68kjit_host_tests --fpu-exc
	$(BUILD)/o2/m68kjit_host_tests --fpu-exc

clean:
	rm -rf $(BUILD)
