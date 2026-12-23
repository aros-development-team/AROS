TEST_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
M68KEMU_DIR := $(abspath $(TEST_DIR)/../../../../rom/m68kemu)
AROS_INCLUDE := $(abspath $(TEST_DIR)/../../../../compiler/include)
PYTHON ?= python3
OPENLIBRARY_ARGS ?=
MEMHEADER_ARGS ?=
HEAP_ALIGNMENT_ARGS ?=
MEMORY_BOUNDS_ARGS ?=

CXXFLAGS = -std=c++20 -Wall -Wextra -Wno-unused-parameter -g \
           -I$(TEST_DIR)/stubs -I$(M68KEMU_DIR) -I$(M68KEMU_DIR)/Moira \
           -idirafter $(AROS_INCLUDE)

TESTS = test_m68kemu test_moira_exec test_hello_thunks test_engine

all: $(TESTS)

CHIPSET_DEPS := $(M68KEMU_DIR)/m68kemu_chipset.c $(M68KEMU_DIR)/m68kemu_chipset.h \
                $(TEST_DIR)/stubs/m68kemu_host_stubs.inc

test_m68kemu: $(TEST_DIR)/test_m68kemu.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<

test_moira_exec: $(TEST_DIR)/test_moira_exec.cpp $(CHIPSET_DEPS)
	$(CXX) $(CXXFLAGS) -o $@ $<

test_hello_thunks: $(TEST_DIR)/test_hello_thunks.cpp $(CHIPSET_DEPS)
	$(CXX) $(CXXFLAGS) -o $@ $<

test_engine: $(TEST_DIR)/test_engine.cpp $(CHIPSET_DEPS)
	$(CXX) $(CXXFLAGS) -o $@ $<

test: all test-memory-bounds test-openlibrary-versions test-memheader
	./test_m68kemu
	./test_moira_exec
	./test_hello_thunks
	./test_engine

test-memory-bounds:
	$(PYTHON) "$(TEST_DIR)/regressions/run_memory_bounds.py" --cxx "$(CXX)" $(MEMORY_BOUNDS_ARGS)

test-memory-bounds-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_memory_bounds.py" --cxx "$(CXX)" --sanitize $(MEMORY_BOUNDS_ARGS)

test-openlibrary-versions:
	$(PYTHON) "$(TEST_DIR)/regressions/run_openlibrary_versions.py" --cxx "$(CXX)" $(OPENLIBRARY_ARGS)

test-openlibrary-versions-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_openlibrary_versions.py" --cxx "$(CXX)" --sanitize $(OPENLIBRARY_ARGS)

# How the pointers native functions return reach the program
NATIVE_RETURNS_ARGS ?=
test: test-native-returns

test-native-returns:
	$(PYTHON) "$(TEST_DIR)/regressions/run_native_returns.py" --cc "$(CC)" $(NATIVE_RETURNS_ARGS)

test-native-returns-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_native_returns.py" --cc "$(CC)" --sanitize $(NATIVE_RETURNS_ARGS)

.PHONY: test-native-returns test-native-returns-sanitize

test: test-readargs

test-readargs:
	CC="$(CC)" $(PYTHON) -B "$(TEST_DIR)/regressions/run_readargs.py"

test-readargs-sanitize:
	CC="$(CC)" $(PYTHON) -B "$(TEST_DIR)/regressions/run_readargs.py" --sanitize

.PHONY: test-readargs test-readargs-sanitize

# input.device guest handler registration, event chains and teardown.
INPUT_HANDLERS_ARGS ?=
test: test-input-handlers
test-input-handlers:
	$(PYTHON) "$(TEST_DIR)/regressions/run_input_handlers.py" --cc "$(CC)" $(INPUT_HANDLERS_ARGS)
test-input-handlers-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_input_handlers.py" --cc "$(CC)" --sanitize $(INPUT_HANDLERS_ARGS)

.PHONY: test-input-handlers test-input-handlers-sanitize

test-memheader:
	$(PYTHON) "$(TEST_DIR)/regressions/run_memheader.py" --cc "$(CC)" $(MEMHEADER_ARGS)

test-memheader-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_memheader.py" --cc "$(CC)" --sanitize $(MEMHEADER_ARGS)

test: test-heap-alignment

test-heap-alignment:
	$(PYTHON) "$(TEST_DIR)/regressions/run_memheader.py" --heap-alignment --cc "$(CC)" $(HEAP_ALIGNMENT_ARGS)

test-heap-alignment-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_memheader.py" --heap-alignment --cc "$(CC)" --sanitize $(HEAP_ALIGNMENT_ARGS)

.PHONY: test-heap-alignment test-heap-alignment-sanitize

# Intuition Remember lists in program memory.
REMEMBER_GUEST_ARGS ?=
test: test-remember-guest test-remember-guest-sanitize

test-remember-guest:
	$(PYTHON) "$(TEST_DIR)/regressions/run_remember_guest.py" --cc "$(CC)" $(REMEMBER_GUEST_ARGS)

test-remember-guest-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_remember_guest.py" --cc "$(CC)" --sanitize $(REMEMBER_GUEST_ARGS)

.PHONY: test-remember-guest test-remember-guest-sanitize

clean:
	rm -f $(TESTS)

.PHONY: all test test-memheader test-memheader-sanitize test-openlibrary-versions test-openlibrary-versions-sanitize test-memory-bounds test-memory-bounds-sanitize clean

# The thunk tables against the library interfaces; no compiler is needed.
test: test-thunk-tables

test-thunk-tables:
	$(PYTHON) "$(TEST_DIR)/regressions/run_thunk_tables.py"

.PHONY: test-thunk-tables

# The full host suite already requires this Moira checkout.
LIBRARY_LOADING_ARGS ?=
test: test-math-library-versions

test-math-library-versions:
	$(PYTHON) "$(TEST_DIR)/regressions/run_math_library_versions.py" --cc "$(CC)" $(MATH_LIBRARY_VERSIONS_ARGS)

test-math-library-versions-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_math_library_versions.py" --cc "$(CC)" --sanitize $(MATH_LIBRARY_VERSIONS_ARGS)

.PHONY: test-math-library-versions test-math-library-versions-sanitize

# Math thunk operand order and condition codes.
MATH_ORDER_ARGS ?=
test: test-math-order

test-math-order:
	$(PYTHON) "$(TEST_DIR)/regressions/run_math_order.py" --cc "$(CC)" $(MATH_ORDER_ARGS)

test-math-order-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_math_order.py" --cc "$(CC)" --sanitize $(MATH_ORDER_ARGS)

.PHONY: test-math-order test-math-order-sanitize

test: test-library-loading-versions

test-library-loading-versions:
	$(PYTHON) "$(TEST_DIR)/regressions/run_library_loading_versions.py" --cxx "$(CXX)" $(LIBRARY_LOADING_ARGS)

test-library-loading-versions-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_library_loading_versions.py" --cxx "$(CXX)" --sanitize $(LIBRARY_LOADING_ARGS)

.PHONY: test-library-loading-versions test-library-loading-versions-sanitize

test-library-open-registers:
	$(PYTHON) "$(TEST_DIR)/regressions/run_library_loading_versions.py" --cxx "$(CXX)" --registers-only $(LIBRARY_LOADING_ARGS)

test-library-open-registers-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_library_loading_versions.py" --cxx "$(CXX)" --registers-only --sanitize $(LIBRARY_LOADING_ARGS)

.PHONY: test-library-open-registers test-library-open-registers-sanitize

# Patch and chain to projected and 68k library vectors.
SETFUNCTION_ARGS ?=
test: test-setfunction

test-setfunction:
	$(PYTHON) "$(TEST_DIR)/regressions/run_setfunction.py" --cxx "$(CXX)" $(SETFUNCTION_ARGS)

test-setfunction-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_setfunction.py" --cxx "$(CXX)" --sanitize $(SETFUNCTION_ARGS)

.PHONY: test-setfunction test-setfunction-sanitize

# Requested root-stack reservation: ordinary fixture in test, sanitizer optional.
REQUESTED_STACK_ARGS ?=
test: test-requested-stack

test-requested-stack:
	$(PYTHON) "$(TEST_DIR)/regressions/run_requested_stack.py" --cc "$(CC)" $(REQUESTED_STACK_ARGS)

test-requested-stack-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_requested_stack.py" --cc "$(CC)" --sanitize $(REQUESTED_STACK_ARGS)

.PHONY: test-requested-stack test-requested-stack-sanitize

# Stack fields of the root Process, children and native-only Processes.
PROCESS_STACK_ARGS ?=
test: test-process-stack

test-process-stack:
	$(PYTHON) "$(TEST_DIR)/regressions/run_process_stack.py" --cc "$(CC)" $(PROCESS_STACK_ARGS)

test-process-stack-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_process_stack.py" --cc "$(CC)" --sanitize $(PROCESS_STACK_ARGS)

.PHONY: test-process-stack test-process-stack-sanitize

# Process stream borrowing and translation: ordinary fixture in test, sanitizer optional.
PROCESS_STREAMS_ARGS ?=
test: test-process-streams

test-process-streams:
	$(PYTHON) "$(TEST_DIR)/regressions/run_process_streams.py" --cc "$(CC)" $(PROCESS_STREAMS_ARGS)

test-process-streams-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_process_streams.py" --cc "$(CC)" --sanitize $(PROCESS_STREAMS_ARGS)

.PHONY: test-process-streams test-process-streams-sanitize

# Process pr_CurrentDir projection and CurrentDir() live sync: ordinary fixture in test, sanitizer optional.
PROCESS_CURDIR_ARGS ?=
test: test-process-curdir

test-process-curdir:
	$(PYTHON) "$(TEST_DIR)/regressions/run_process_curdir.py" --cc "$(CC)" $(PROCESS_CURDIR_ARGS)

test-process-curdir-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_process_curdir.py" --cc "$(CC)" --sanitize $(PROCESS_CURDIR_ARGS)

.PHONY: test-process-curdir test-process-curdir-sanitize

# DOS lock handle the program holds more than once (native DOS returned the same lock): both fixtures in test.
LOCK_HANDLE_COUNT_ARGS ?=
test: test-lock-handle-count test-lock-handle-count-sanitize

test-lock-handle-count:
	$(PYTHON) "$(TEST_DIR)/regressions/run_lock_handle_count.py" --cc "$(CC)" $(LOCK_HANDLE_COUNT_ARGS)

test-lock-handle-count-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_lock_handle_count.py" --cc "$(CC)" --sanitize $(LOCK_HANDLE_COUNT_ARGS)

.PHONY: test-lock-handle-count test-lock-handle-count-sanitize

# Projected FileHandles and StandardPackets sent through Exec PutMsg.
FILEHANDLE_PACKETS_ARGS ?=
test: test-filehandle-packets

test-filehandle-packets:
	$(PYTHON) "$(TEST_DIR)/regressions/run_filehandle_packets.py" --cc "$(CC)" $(FILEHANDLE_PACKETS_ARGS)

test-filehandle-packets-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_filehandle_packets.py" --cc "$(CC)" --sanitize $(FILEHANDLE_PACKETS_ARGS)

.PHONY: test-filehandle-packets test-filehandle-packets-sanitize

# DOS SendPkt with a packet and ports in program memory.
SENDPKT_PROGRAM_PACKET_ARGS ?=
test: test-sendpkt-program-packet

test-sendpkt-program-packet:
	$(PYTHON) "$(TEST_DIR)/regressions/run_filehandle_packets.py" --cc "$(CC)" --sendpkt $(SENDPKT_PROGRAM_PACKET_ARGS)

test-sendpkt-program-packet-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_filehandle_packets.py" --cc "$(CC)" --sendpkt --sanitize $(SENDPKT_PROGRAM_PACKET_ARGS)

.PHONY: test-sendpkt-program-packet test-sendpkt-program-packet-sanitize

# Stale FileHandle BPTRs after Close() never reach native DOS as guest memory.
FILEHANDLE_STALE_ARGS ?=
test: test-filehandle-stale test-filehandle-stale-sanitize

test-filehandle-stale:
	$(PYTHON) "$(TEST_DIR)/regressions/run_filehandle_stale.py" --cc "$(CC)" $(FILEHANDLE_STALE_ARGS)

test-filehandle-stale-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_filehandle_stale.py" --cc "$(CC)" --sanitize $(FILEHANDLE_STALE_ARGS)

.PHONY: test-filehandle-stale test-filehandle-stale-sanitize

# Exec ports, I/O requests, tasks, CopyMem and NewMinList: ordinary fixture in test, sanitizer optional.
EXEC_PORTS_ARGS ?=
test: test-exec-ports

test-exec-ports:
	$(PYTHON) "$(TEST_DIR)/regressions/run_exec_ports.py" --cc "$(CC)" $(EXEC_PORTS_ARGS)

test-exec-ports-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_exec_ports.py" --cc "$(CC)" --sanitize $(EXEC_PORTS_ARGS)

.PHONY: test-exec-ports test-exec-ports-sanitize

MENUVERIFY_CODE_ARGS ?=
test: test-menuverify-code test-menuverify-code-sanitize
test-menuverify-code:
	$(PYTHON) "$(TEST_DIR)/regressions/run_menuverify_code.py" --cc "$(CC)" $(MENUVERIFY_CODE_ARGS)
test-menuverify-code-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_menuverify_code.py" --cc "$(CC)" --sanitize $(MENUVERIFY_CODE_ARGS)

.PHONY: test-menuverify-code test-menuverify-code-sanitize

# InitStruct through exec's manual and generated lookup.
EXEC_INITSTRUCT_ARGS ?=
test: test-exec-initstruct test-exec-initstruct-sanitize

test-exec-initstruct:
	$(PYTHON) "$(TEST_DIR)/regressions/run_exec_initstruct.py" --cc "$(CC)" $(EXEC_INITSTRUCT_ARGS)

test-exec-initstruct-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_exec_initstruct.py" --cc "$(CC)" --sanitize $(EXEC_INITSTRUCT_ARGS)

.PHONY: test-exec-initstruct test-exec-initstruct-sanitize

# Semaphore routing between guest memory and native Exec: ordinary fixture in test, sanitizer optional.
SEMAPHORE_ROUTING_ARGS ?=
test: test-semaphore-routing

test-semaphore-routing:
	$(PYTHON) "$(TEST_DIR)/regressions/run_semaphore_routing.py" --cxx "$(CXX)" $(SEMAPHORE_ROUTING_ARGS)

test-semaphore-routing-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_semaphore_routing.py" --cxx "$(CXX)" --sanitize $(SEMAPHORE_ROUTING_ARGS)

.PHONY: test-semaphore-routing test-semaphore-routing-sanitize

# Initial Process arguments: ordinary fixture in test, sanitizer optional.
INITIAL_ARGUMENTS_ARGS ?=
test: test-initial-arguments

test-initial-arguments:
	$(PYTHON) "$(TEST_DIR)/regressions/run_initial_arguments.py" --cc "$(CC)" $(INITIAL_ARGUMENTS_ARGS)

test-initial-arguments-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_initial_arguments.py" --cc "$(CC)" --sanitize $(INITIAL_ARGUMENTS_ARGS)

.PHONY: test-initial-arguments test-initial-arguments-sanitize

# Guest GetArgStr and SetArgStr: ordinary fixture in test, sanitizer optional.
ARGUMENT_APIS_ARGS ?=
test: test-argument-apis

test-argument-apis:
	$(PYTHON) "$(TEST_DIR)/regressions/run_argument_apis.py" --cc "$(CC)" $(ARGUMENT_APIS_ARGS)

test-argument-apis-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_argument_apis.py" --cc "$(CC)" --sanitize $(ARGUMENT_APIS_ARGS)

.PHONY: test-argument-apis test-argument-apis-sanitize

# 68k disk library loading on well-formed and malformed images: ordinary fixture in test, sanitizer optional.
LIBRARY_LOADING_BOUNDS_ARGS ?=
test: test-library-loading-bounds

test-library-loading-bounds:
	$(PYTHON) "$(TEST_DIR)/regressions/run_library_loading_bounds.py" --cxx "$(CXX)" $(LIBRARY_LOADING_BOUNDS_ARGS)

test-library-loading-bounds-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_library_loading_bounds.py" --cxx "$(CXX)" --sanitize $(LIBRARY_LOADING_BOUNDS_ARGS)

.PHONY: test-library-loading-bounds test-library-loading-bounds-sanitize

# Manual-resident library slot reservation and release: ordinary fixture in test, sanitizer optional.
MANUAL_LIBRARY_SLOTS_ARGS ?=
test: test-manual-library-slots

test-manual-library-slots:
	$(PYTHON) "$(TEST_DIR)/regressions/run_manual_library_slots.py" --cxx "$(CXX)" $(MANUAL_LIBRARY_SLOTS_ARGS)

test-manual-library-slots-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_manual_library_slots.py" --cxx "$(CXX)" --sanitize $(MANUAL_LIBRARY_SLOTS_ARGS)

.PHONY: test-manual-library-slots test-manual-library-slots-sanitize

# 68k library table growth and cached OpenLibrary
M68KLIB_TABLE_ARGS ?=
test: test-m68klib-table

test-m68klib-table:
	$(PYTHON) "$(TEST_DIR)/regressions/run_m68klib_table.py" --cxx "$(CXX)" $(M68KLIB_TABLE_ARGS)

test-m68klib-table-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_m68klib_table.py" --cxx "$(CXX)" --sanitize $(M68KLIB_TABLE_ARGS)

.PHONY: test-m68klib-table test-m68klib-table-sanitize

# Hunk files read into containment, well-formed and malformed: ordinary fixture in test, sanitizer optional.
HUNK_FILE_LOADER_ARGS ?=
test: test-hunk-file-loader

test-hunk-file-loader:
	$(PYTHON) "$(TEST_DIR)/regressions/run_hunk_file_loader.py" --cxx "$(CXX)" $(HUNK_FILE_LOADER_ARGS)

test-hunk-file-loader-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_hunk_file_loader.py" --cxx "$(CXX)" --sanitize $(HUNK_FILE_LOADER_ARGS)

.PHONY: test-hunk-file-loader test-hunk-file-loader-sanitize

# Copy of a LoadSeg() seglist into containment, and its release: ordinary fixture in test, sanitizer optional.
SEGLIST_COPY_ARGS ?=
test: test-seglist-copy

test-seglist-copy:
	$(PYTHON) "$(TEST_DIR)/regressions/run_seglist_copy.py" --cxx "$(CXX)" $(SEGLIST_COPY_ARGS)

test-seglist-copy-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_seglist_copy.py" --cxx "$(CXX)" --sanitize $(SEGLIST_COPY_ARGS)

.PHONY: test-seglist-copy test-seglist-copy-sanitize

# Memory placement of copied DOS hunks. Ordinary fixture in test, sanitizer optional.
HUNK_MEMFLAGS_ARGS ?=
test: test-hunk-memflags

test-hunk-memflags:
	$(PYTHON) "$(TEST_DIR)/regressions/run_hunk_memflags.py" --cc "$(CC)" $(HUNK_MEMFLAGS_ARGS)

test-hunk-memflags-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_hunk_memflags.py" --cc "$(CC)" --sanitize $(HUNK_MEMFLAGS_ARGS)

.PHONY: test-hunk-memflags test-hunk-memflags-sanitize

# LoadSeg()/NewLoadSeg() for 68k programs: the seglist in containment and its record. Ordinary fixture in test, sanitizer optional.
LOADSEG_GUEST_ARGS ?=
test: test-loadseg-guest

test-loadseg-guest:
	$(PYTHON) "$(TEST_DIR)/regressions/run_loadseg_guest.py" --cxx "$(CXX)" $(LOADSEG_GUEST_ARGS)

test-loadseg-guest-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_loadseg_guest.py" --cxx "$(CXX)" --sanitize $(LOADSEG_GUEST_ARGS)

.PHONY: test-loadseg-guest test-loadseg-guest-sanitize

# AllocBitMap result projection: ordinary fixture in test, sanitizer optional.
BITMAP_RESULT_ARGS ?=
test: test-cgx-bitmap-attr

test-cgx-bitmap-attr:
	$(PYTHON) "$(TEST_DIR)/regressions/run_cgx_bitmap_attr.py" --cc "$(CC)" $(CGX_BITMAP_ATTR_ARGS)

test-cgx-bitmap-attr-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_cgx_bitmap_attr.py" --cc "$(CC)" --sanitize $(CGX_BITMAP_ATTR_ARGS)

.PHONY: test-cgx-bitmap-attr test-cgx-bitmap-attr-sanitize

CGX_BITMAP_LOCK_ARGS ?=
test: test-cgx-bitmap-lock

test-cgx-bitmap-lock:
	$(PYTHON) "$(TEST_DIR)/regressions/run_cgx_bitmap_lock.py" --cc "$(CC)" $(CGX_BITMAP_LOCK_ARGS)

test-cgx-bitmap-lock-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_cgx_bitmap_lock.py" --cc "$(CC)" \
		--sanitize $(CGX_BITMAP_LOCK_ARGS)

.PHONY: test-cgx-bitmap-lock test-cgx-bitmap-lock-sanitize

test: test-bitmap-result

test-bitmap-result:
	$(PYTHON) "$(TEST_DIR)/regressions/run_bitmap_result.py" --cc "$(CC)" $(BITMAP_RESULT_ARGS)

test-bitmap-result-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_bitmap_result.py" --cc "$(CC)" --sanitize $(BITMAP_RESULT_ARGS)

.PHONY: test-bitmap-result test-bitmap-result-sanitize

UPDATE_BITMAP_ARGS ?=
test: test-update-bitmap test-update-bitmap-sanitize

test-update-bitmap:
	$(PYTHON) "$(TEST_DIR)/regressions/run_update_bitmap.py" --cc "$(CC)" $(UPDATE_BITMAP_ARGS)

test-update-bitmap-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_update_bitmap.py" --cc "$(CC)" --sanitize $(UPDATE_BITMAP_ARGS)

.PHONY: test-update-bitmap test-update-bitmap-sanitize

ALLOC_RASTER_ARGS ?=
test: test-alloc-raster test-alloc-raster-sanitize

test-alloc-raster:
	$(PYTHON) "$(TEST_DIR)/regressions/run_alloc_raster.py" --cc "$(CC)" $(ALLOC_RASTER_ARGS)

test-alloc-raster-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_alloc_raster.py" --cc "$(CC)" --sanitize $(ALLOC_RASTER_ARGS)

.PHONY: test-alloc-raster test-alloc-raster-sanitize
BITMAP_SCALE_ARGS ?=
test: test-bitmap-scale test-bitmap-scale-sanitize

test-bitmap-scale:
	$(PYTHON) "$(TEST_DIR)/regressions/run_bitmap_scale.py" --cc "$(CC)" $(BITMAP_SCALE_ARGS)

test-bitmap-scale-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_bitmap_scale.py" --cc "$(CC)" --sanitize $(BITMAP_SCALE_ARGS)

.PHONY: test-bitmap-scale test-bitmap-scale-sanitize

ALLOC_SPRITE_DATA_ARGS ?=
test: test-alloc-sprite-data test-alloc-sprite-data-sanitize

test-alloc-sprite-data:
	$(PYTHON) "$(TEST_DIR)/regressions/run_alloc_sprite_data.py" --cc "$(CC)" $(ALLOC_SPRITE_DATA_ARGS)

test-alloc-sprite-data-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_alloc_sprite_data.py" --cc "$(CC)" --sanitize $(ALLOC_SPRITE_DATA_ARGS)

.PHONY: test-alloc-sprite-data test-alloc-sprite-data-sanitize

DATATYPES_RDT1_ARGS ?=
test: test-datatypes-rdt1

test-datatypes-rdt1:
	$(PYTHON) "$(TEST_DIR)/regressions/run_datatypes_rdt1.py" --cc "$(CC)" $(DATATYPES_RDT1_ARGS)

test-datatypes-rdt1-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_datatypes_rdt1.py" --cc "$(CC)" --sanitize $(DATATYPES_RDT1_ARGS)

.PHONY: test-datatypes-rdt1 test-datatypes-rdt1-sanitize

# iffparse.library for a 68k program: the IFFHandle and its stream. Plain and sanitizer runs both in test.
IFFPARSE_PROGRAM_ARGS ?=
test: test-iffparse-program test-iffparse-program-sanitize

test-iffparse-program:
	$(PYTHON) "$(TEST_DIR)/regressions/run_iffparse_program.py" --cc "$(CC)" $(IFFPARSE_PROGRAM_ARGS)

test-iffparse-program-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_iffparse_program.py" --cc "$(CC)" --sanitize $(IFFPARSE_PROGRAM_ARGS)

.PHONY: test-iffparse-program test-iffparse-program-sanitize

PREFERENCES_FIELDS_ARGS ?=
test: test-preferences-fields test-preferences-fields-sanitize

test-preferences-fields:
	$(PYTHON) "$(TEST_DIR)/regressions/run_preferences_fields.py" --cc "$(CC)" $(PREFERENCES_FIELDS_ARGS)

test-preferences-fields-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_preferences_fields.py" --cc "$(CC)" --sanitize $(PREFERENCES_FIELDS_ARGS)

.PHONY: test-preferences-fields test-preferences-fields-sanitize

CHANGE_VP_BITMAP_ARGS ?=
test: test-change-vp-bitmap test-change-vp-bitmap-sanitize

test-change-vp-bitmap:
	$(PYTHON) "$(TEST_DIR)/regressions/run_change_vp_bitmap.py" --cc "$(CC)" $(CHANGE_VP_BITMAP_ARGS)

test-change-vp-bitmap-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_change_vp_bitmap.py" --cc "$(CC)" --sanitize $(CHANGE_VP_BITMAP_ARGS)

.PHONY: test-change-vp-bitmap test-change-vp-bitmap-sanitize

# Generated shadow layouts follow the build: ordinary fixture in test, sanitizer optional.
SHADOW_LAYOUTS_ARGS ?=
test: test-cgx-rastport

test-cgx-rastport:
	$(PYTHON) "$(TEST_DIR)/regressions/run_cgx_rastport.py" --cc "$(CC)" $(CGX_RASTPORT_ARGS)

test-cgx-rastport-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_cgx_rastport.py" --cc "$(CC)" --sanitize $(CGX_RASTPORT_ARGS)

.PHONY: test-cgx-rastport test-cgx-rastport-sanitize

IMAGE_POINT_ERASE_ARGS ?=
test: test-image-point-erase test-image-point-erase-sanitize

test-image-point-erase:
	$(PYTHON) "$(TEST_DIR)/regressions/run_image_point_erase.py" --cc "$(CC)" $(IMAGE_POINT_ERASE_ARGS)

test-image-point-erase-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_image_point_erase.py" --cc "$(CC)" --sanitize $(IMAGE_POINT_ERASE_ARGS)

.PHONY: test-image-point-erase test-image-point-erase-sanitize

test: test-shadow-layouts

test-shadow-layouts:
	$(PYTHON) "$(TEST_DIR)/regressions/run_shadow_layouts.py" --cc "$(CC)" $(SHADOW_LAYOUTS_ARGS)

test-shadow-layouts-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_shadow_layouts.py" --cc "$(CC)" --sanitize $(SHADOW_LAYOUTS_ARGS)

.PHONY: test-shadow-layouts test-shadow-layouts-sanitize

# MakeClass and class stand-ins with the shadow table full: ordinary fixture in test, sanitizer optional.
BOOPSI_MAKECLASS_SHADOW_CAP_ARGS ?=
test: test-boopsi-makeclass-shadow-cap

test-boopsi-makeclass-shadow-cap:
	$(PYTHON) "$(TEST_DIR)/regressions/run_boopsi_makeclass_shadow_cap.py" --cxx "$(CXX)" $(BOOPSI_MAKECLASS_SHADOW_CAP_ARGS)

test-boopsi-makeclass-shadow-cap-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_boopsi_makeclass_shadow_cap.py" --cxx "$(CXX)" --sanitize $(BOOPSI_MAKECLASS_SHADOW_CAP_ARGS)

.PHONY: test-boopsi-makeclass-shadow-cap test-boopsi-makeclass-shadow-cap-sanitize

# A 68k child without a guest Process: ordinary fixture in test, sanitizer optional.
CHILD_PROJECTION_ARGS ?=
test: test-child-projection

test-child-projection:
	$(PYTHON) "$(TEST_DIR)/regressions/run_child_projection.py" --cc "$(CC)" $(CHILD_PROJECTION_ARGS)

test-child-projection-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_child_projection.py" --cc "$(CC)" --sanitize $(CHILD_PROJECTION_ARGS)

.PHONY: test-child-projection test-child-projection-sanitize

# Requester Window pointers at CreateNewProc and initial Process projection.
WINDOWPTR_ARGS ?=
test: test-windowptr test-windowptr-sanitize

test-windowptr:
	$(PYTHON) "$(TEST_DIR)/regressions/run_windowptr.py" --cc "$(CC)" $(WINDOWPTR_ARGS)

test-windowptr-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_windowptr.py" --cc "$(CC)" --sanitize $(WINDOWPTR_ARGS)

.PHONY: test-windowptr test-windowptr-sanitize

# Exec tasks created from 68k code.
EXEC_ADDTASK_ARGS ?=
test: test-exec-addtask

test-exec-addtask:
	$(PYTHON) "$(TEST_DIR)/regressions/run_exec_addtask.py" --cxx "$(CXX)" $(EXEC_ADDTASK_ARGS)

test-exec-addtask-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_exec_addtask.py" --cxx "$(CXX)" --sanitize $(EXEC_ADDTASK_ARGS)

.PHONY: test-exec-addtask test-exec-addtask-sanitize

# ExecBase lists and scheduler fields kept out of the native SysBase: ordinary fixture in test, sanitizer optional.
EXECBASE_PRIVATE_ARGS ?=
test: test-execbase-private

test-execbase-private:
	$(PYTHON) "$(TEST_DIR)/regressions/run_execbase_private.py" --cc "$(CC)" $(EXECBASE_PRIVATE_ARGS)

test-execbase-private-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_execbase_private.py" --cc "$(CC)" --sanitize $(EXECBASE_PRIVATE_ARGS)

test-exec-forbid-regs:
	$(PYTHON) "$(TEST_DIR)/regressions/run_execbase_private.py" --cc "$(CC)" --registers-only $(EXECBASE_PRIVATE_ARGS)

test-exec-forbid-regs-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_execbase_private.py" --cc "$(CC)" --registers-only --sanitize $(EXECBASE_PRIVATE_ARGS)

.PHONY: test-execbase-private test-execbase-private-sanitize test-exec-forbid-regs test-exec-forbid-regs-sanitize

# Exec FindName() on the guest library registry.
FINDNAME_M68KLIBS_ARGS ?=
test: test-findname-m68klibs

test-findname-m68klibs:
	$(PYTHON) "$(TEST_DIR)/regressions/run_findname_m68klibs.py" --cc "$(CC)" $(FINDNAME_M68KLIBS_ARGS)

test-findname-m68klibs-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_findname_m68klibs.py" --cc "$(CC)" --sanitize $(FINDNAME_M68KLIBS_ARGS)

.PHONY: test-findname-m68klibs test-findname-m68klibs-sanitize

# ExecBase ThisTask follows the guest task that takes the GIL.
EXECBASE_THISTASK_ARGS ?=
test: test-execbase-thistask

test-execbase-thistask:
	$(PYTHON) "$(TEST_DIR)/regressions/run_execbase_thistask.py" --cc "$(CC)" $(EXECBASE_THISTASK_ARGS)

test-execbase-thistask-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_execbase_thistask.py" --cc "$(CC)" --sanitize $(EXECBASE_THISTASK_ARGS)

.PHONY: test-execbase-thistask test-execbase-thistask-sanitize

# The records of the BOOPSI classes a 68k program makes, across their first block
CLASS_STORAGE_ARGS ?=
test: test-class-storage

test-class-storage:
	$(PYTHON) "$(TEST_DIR)/regressions/run_class_storage.py" --cxx "$(CXX)" $(CLASS_STORAGE_ARGS)

test-class-storage-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_class_storage.py" --cxx "$(CXX)" --sanitize $(CLASS_STORAGE_ARGS)

.PHONY: test-class-storage test-class-storage-sanitize

# 68k BOOPSI class layout on rootclass vs mirror-backed native classes: ordinary fixture in test, sanitizer optional.
CLASS_LAYOUT_ARGS ?=
test: test-class-layout

test-class-layout:
	$(PYTHON) "$(TEST_DIR)/regressions/run_class_layout.py" --cxx "$(CXX)" $(CLASS_LAYOUT_ARGS)

test-class-layout-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_class_layout.py" --cxx "$(CXX)" --sanitize $(CLASS_LAYOUT_ARGS)

.PHONY: test-class-layout test-class-layout-sanitize

# BOOPSI objects allocated by 68k classes themselves: ordinary fixture in test, sanitizer optional.
GUEST_OBJECTS_ARGS ?=
test: test-guest-objects

test-guest-objects:
	$(PYTHON) "$(TEST_DIR)/regressions/run_guest_objects.py" --cxx "$(CXX)" $(GUEST_OBJECTS_ARGS)

test-guest-objects-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_guest_objects.py" --cxx "$(CXX)" --sanitize $(GUEST_OBJECTS_ARGS)

.PHONY: test-guest-objects test-guest-objects-sanitize

# BOOPSI guest-memory OM_ADDTAIL/OM_REMOVE dispatch on rootclass: ordinary fixture in test, sanitizer optional.
BOOPSI_GUEST_LIST_DISPATCH_ARGS ?=
test: test-boopsi-guest-list-dispatch

test-boopsi-guest-list-dispatch:
	$(PYTHON) "$(TEST_DIR)/regressions/run_boopsi_guest_list_dispatch.py" --cxx "$(CXX)" $(BOOPSI_GUEST_LIST_DISPATCH_ARGS)

test-boopsi-guest-list-dispatch-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_boopsi_guest_list_dispatch.py" --cxx "$(CXX)" --sanitize $(BOOPSI_GUEST_LIST_DISPATCH_ARGS)

.PHONY: test-boopsi-guest-list-dispatch test-boopsi-guest-list-dispatch-sanitize

# BOOPSI bounded dense-block guest-object capacity (512 to 8192): ordinary fixture in test, sanitizer optional.
BOOPSI_GOBJ_CAPACITY_ARGS ?=
test: test-boopsi-gobj-capacity

test-boopsi-gobj-capacity:
	$(PYTHON) "$(TEST_DIR)/regressions/run_boopsi_gobj_capacity.py" --cxx "$(CXX)" $(BOOPSI_GOBJ_CAPACITY_ARGS)

test-boopsi-gobj-capacity-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_boopsi_gobj_capacity.py" --cxx "$(CXX)" --sanitize $(BOOPSI_GOBJ_CAPACITY_ARGS)

.PHONY: test-boopsi-gobj-capacity test-boopsi-gobj-capacity-sanitize

# GadTools listview sentinels and numeric tag translation.
GTLV_LABELS_ARGS ?=
test: test-gtlv-labels test-gtlv-labels-sanitize

test-gtlv-labels:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gtlv_labels.py" --cc "$(CC)" $(GTLV_LABELS_ARGS)

test-gtlv-labels-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gtlv_labels.py" --cc "$(CC)" --sanitize $(GTLV_LABELS_ARGS)

.PHONY: test-gtlv-labels test-gtlv-labels-sanitize

# GadTools slider display functions on the input callback CPU.
test: test-gtsl-dispfunc test-gtsl-dispfunc-sanitize

test-gtsl-dispfunc:
	CXX="$(CXX)" $(PYTHON) -B "$(TEST_DIR)/regressions/run_gtsl_dispfunc.py"

test-gtsl-dispfunc-sanitize:
	CXX="$(CXX)" $(PYTHON) -B "$(TEST_DIR)/regressions/run_gtsl_dispfunc.py" --sanitize

.PHONY: test-gtsl-dispfunc test-gtsl-dispfunc-sanitize

# GadTools native children and Intuition list counts and positions.
test: test-gadtools-children test-gadtools-children-sanitize

test-gadtools-children:
	CC="$(CC)" $(PYTHON) -B "$(TEST_DIR)/regressions/run_gadtools_children.py"

test-gadtools-children-sanitize:
	CC="$(CC)" $(PYTHON) -B "$(TEST_DIR)/regressions/run_gadtools_children.py" --sanitize

.PHONY: test-gadtools-children test-gadtools-children-sanitize

# GadTools INTEGER_KIND and STRING_KIND StringInfo mirroring.
GADTOOLS_STRINGINFO_ARGS ?=
test: test-gadtools-stringinfo test-gadtools-stringinfo-sanitize

test-gadtools-stringinfo:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gadtools_stringinfo.py" --cc "$(CC)" $(GADTOOLS_STRINGINFO_ARGS)

test-gadtools-stringinfo-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gadtools_stringinfo.py" --cc "$(CC)" --sanitize $(GADTOOLS_STRINGINFO_ARGS)

.PHONY: test-gadtools-stringinfo test-gadtools-stringinfo-sanitize

# Font bridge (TextAttr/TTextAttr and TextFont names): ordinary fixture in test, sanitizer optional.
FONT_BRIDGE_ARGS ?=
test: test-font-bridge

test-font-bridge:
	$(PYTHON) "$(TEST_DIR)/regressions/run_font_bridge.py" --cxx "$(CXX)" $(FONT_BRIDGE_ARGS)

test-font-bridge-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_font_bridge.py" --cxx "$(CXX)" --sanitize $(FONT_BRIDGE_ARGS)

.PHONY: test-font-bridge test-font-bridge-sanitize

FONT_EXTENT_ARGS ?=
test: test-font-extent test-font-extent-sanitize

test-font-extent:
	$(PYTHON) "$(TEST_DIR)/regressions/run_font_extent.py" --cc "$(CC)" $(FONT_EXTENT_ARGS)

test-font-extent-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_font_extent.py" --cc "$(CC)" --sanitize $(FONT_EXTENT_ARGS)

.PHONY: test-font-extent test-font-extent-sanitize

WEIGHTAMATCH_ARGS ?=
test: test-weightamatch test-weightamatch-sanitize

test-weightamatch:
	$(PYTHON) "$(TEST_DIR)/regressions/run_weightamatch.py" --cc "$(CC)" $(WEIGHTAMATCH_ARGS)

test-weightamatch-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_weightamatch.py" --cc "$(CC)" --sanitize $(WEIGHTAMATCH_ARGS)

.PHONY: test-weightamatch test-weightamatch-sanitize

# locale.library FormatString() from 68k code: ordinary fixture in test, sanitizer optional.
LOCALE_FORMATSTRING_ARGS ?=
test: test-locale-formatstring

test-locale-formatstring:
	$(PYTHON) "$(TEST_DIR)/regressions/run_locale_formatstring.py" --cc "$(CC)" $(LOCALE_FORMATSTRING_ARGS)

test-locale-formatstring-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_locale_formatstring.py" --cc "$(CC)" --sanitize $(LOCALE_FORMATSTRING_ARGS)

.PHONY: test-locale-formatstring test-locale-formatstring-sanitize

# Graphics pen ownership through context destruction.
RELEASE_PENS_ARGS ?=
test: test-release-pens test-release-pens-sanitize

test-release-pens:
	$(PYTHON) "$(TEST_DIR)/regressions/run_release_pens.py" --cc "$(CC)" $(RELEASE_PENS_ARGS)

test-release-pens-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_release_pens.py" --cc "$(CC)" --sanitize $(RELEASE_PENS_ARGS)

.PHONY: test-release-pens test-release-pens-sanitize

# DeleteMsgPort shadow lifecycle: ordinary fixture in test, sanitizer optional.
DELETEMSGPORT_SHADOW_ARGS ?=
test: test-deletemsgport-shadow

test-deletemsgport-shadow:
	$(PYTHON) "$(TEST_DIR)/regressions/run_deletemsgport_shadow.py" --cxx "$(CXX)" $(DELETEMSGPORT_SHADOW_ARGS)

test-deletemsgport-shadow-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_deletemsgport_shadow.py" --cxx "$(CXX)" --sanitize $(DELETEMSGPORT_SHADOW_ARGS)

.PHONY: test-deletemsgport-shadow test-deletemsgport-shadow-sanitize

# SetWindowTitles keeps the window and screen title sentinels independently.
SETWINDOWTITLES_ARGS ?=
test: test-setwindowtitles test-setwindowtitles-sanitize

test-setwindowtitles:
	$(PYTHON) "$(TEST_DIR)/regressions/run_setwindowtitles.py" --cc "$(CC)" $(SETWINDOWTITLES_ARGS)

test-setwindowtitles-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_setwindowtitles.py" --cc "$(CC)" --sanitize $(SETWINDOWTITLES_ARGS)

.PHONY: test-setwindowtitles test-setwindowtitles-sanitize

# CloseScreen must keep shadow, planes, and base links intact when native refuses.
CLOSESCREEN_REFUSED_ARGS ?=
test: test-closescreen-refused test-closescreen-refused-sanitize

test-closescreen-refused:
	$(PYTHON) "$(TEST_DIR)/regressions/run_closescreen_refused.py" --cc "$(CC)" $(CLOSESCREEN_REFUSED_ARGS)

test-closescreen-refused-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_closescreen_refused.py" --cc "$(CC)" --sanitize $(CLOSESCREEN_REFUSED_ARGS)

.PHONY: test-closescreen-refused test-closescreen-refused-sanitize

# commodities CreateCxObj object types handed to native code: ordinary fixture in test, sanitizer optional.
CX_OBJECTS_ARGS ?=
test: test-cx-objects

test-cx-objects:
	$(PYTHON) "$(TEST_DIR)/regressions/run_cx_objects.py" --cxx "$(CXX)" $(CX_OBJECTS_ARGS)

test-cx-objects-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_cx_objects.py" --cxx "$(CXX)" --sanitize $(CX_OBJECTS_ARGS)

.PHONY: test-cx-objects test-cx-objects-sanitize

# WBStartup queued only after host setup DOS calls finish: ordinary fixture in test, sanitizer optional.
WBRUN_ASYNCPKT_ARGS ?=
test: test-wbrun-asyncpkt

test-wbrun-asyncpkt:
	$(PYTHON) "$(TEST_DIR)/regressions/run_wbrun_asyncpkt.py" --cxx "$(CXX)" $(WBRUN_ASYNCPKT_ARGS)

test-wbrun-asyncpkt-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_wbrun_asyncpkt.py" --cxx "$(CXX)" --sanitize $(WBRUN_ASYNCPKT_ARGS)

.PHONY: test-wbrun-asyncpkt test-wbrun-asyncpkt-sanitize

# 68k disk library search order, as lddemon's: ordinary fixture in test, sanitizer optional.
LIBRARY_SEARCH_PATHS_ARGS ?=
test: test-library-search-paths

test-library-search-paths:
	$(PYTHON) "$(TEST_DIR)/regressions/run_library_search_paths.py" --cxx "$(CXX)" $(LIBRARY_SEARCH_PATHS_ARGS)

test-library-search-paths-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_library_search_paths.py" --cxx "$(CXX)" --sanitize $(LIBRARY_SEARCH_PATHS_ARGS)

.PHONY: test-library-search-paths test-library-search-paths-sanitize

# Guest RastPort area patterns: ordinary fixture in test, sanitizer optional.
RASTPORT_AREA_PATTERN_ARGS ?=
test: test-rastport-area-pattern

test-rastport-area-pattern:
	$(PYTHON) "$(TEST_DIR)/regressions/run_rastport_area_pattern.py" --cc "$(CC)" $(RASTPORT_AREA_PATTERN_ARGS)

test-rastport-area-pattern-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_rastport_area_pattern.py" --cc "$(CC)" --sanitize $(RASTPORT_AREA_PATTERN_ARGS)

.PHONY: test-rastport-area-pattern test-rastport-area-pattern-sanitize

# Guest GfxBase chip revision and its graphics vector.
GFXBASE_CHIPREV_ARGS ?=
test: test-gfxbase-chiprev test-gfxbase-chiprev-sanitize

test-gfxbase-chiprev:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gfxbase_chiprev.py" --cc "$(CC)" $(GFXBASE_CHIPREV_ARGS)

test-gfxbase-chiprev-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gfxbase_chiprev.py" --cc "$(CC)" --sanitize $(GFXBASE_CHIPREV_ARGS)

.PHONY: test-gfxbase-chiprev test-gfxbase-chiprev-sanitize

# Guest GfxBase->DefaultFont TextFont shadow and OpenFont/CloseFont lifetime.
GFXBASE_DEFAULTFONT_ARGS ?=
test: test-gfxbase-defaultfont test-gfxbase-defaultfont-sanitize

test-gfxbase-defaultfont:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gfxbase_defaultfont.py" --cc "$(CC)" $(GFXBASE_DEFAULTFONT_ARGS)

test-gfxbase-defaultfont-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gfxbase_defaultfont.py" --cc "$(CC)" --sanitize $(GFXBASE_DEFAULTFONT_ARGS)

.PHONY: test-gfxbase-defaultfont test-gfxbase-defaultfont-sanitize

# Device base lib_Version/lib_Revision populated from native io_Device.
DEVICE_BASE_VERSION_ARGS ?=
test: test-device-base-version test-device-base-version-sanitize

test-device-base-version:
	$(PYTHON) "$(TEST_DIR)/regressions/run_device_base_version.py" --cc "$(CC)" $(DEVICE_BASE_VERSION_ARGS)

test-device-base-version-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_device_base_version.py" --cc "$(CC)" --sanitize $(DEVICE_BASE_VERSION_ARGS)

.PHONY: test-device-base-version test-device-base-version-sanitize

# OpenDevice() clears io_Device and io_Unit on refused or failed open.
OPENDEVICE_FAIL_CLEAR_ARGS ?=
test: test-opendevice-fail-clear test-opendevice-fail-clear-sanitize

test-opendevice-fail-clear:
	$(PYTHON) "$(TEST_DIR)/regressions/run_opendevice_fail_clear.py" --cc "$(CC)" $(OPENDEVICE_FAIL_CLEAR_ARGS)

test-opendevice-fail-clear-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_opendevice_fail_clear.py" --cc "$(CC)" --sanitize $(OPENDEVICE_FAIL_CLEAR_ARGS)

.PHONY: test-opendevice-fail-clear test-opendevice-fail-clear-sanitize

# Guest DrawInfo from GetScreenDrawInfo(): its resolution and flags.
DRAWINFO_SHADOW_ARGS ?=
test: test-drawinfo-shadow test-drawinfo-shadow-sanitize

test-drawinfo-shadow:
	$(PYTHON) "$(TEST_DIR)/regressions/run_drawinfo_shadow.py" --cc "$(CC)" $(DRAWINFO_SHADOW_ARGS)

test-drawinfo-shadow-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_drawinfo_shadow.py" --cc "$(CC)" --sanitize $(DRAWINFO_SHADOW_ARGS)

.PHONY: test-drawinfo-shadow test-drawinfo-shadow-sanitize

# intuition LockPubScreenList: a copy of the list the program can walk.
PUBSCREENLIST_ARGS ?=
test: test-pubscreenlist test-pubscreenlist-sanitize

test-pubscreenlist:
	$(PYTHON) "$(TEST_DIR)/regressions/run_pubscreenlist.py" --cc "$(CC)" $(PUBSCREENLIST_ARGS)

test-pubscreenlist-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_pubscreenlist.py" --cc "$(CC)" --sanitize $(PUBSCREENLIST_ARGS)

.PHONY: test-pubscreenlist test-pubscreenlist-sanitize

# Guest ColorMap from GetColorMap(): its Flags.
COLORMAP_SHADOW_ARGS ?=
test: test-colormap-shadow test-colormap-shadow-sanitize

test-colormap-shadow:
	$(PYTHON) "$(TEST_DIR)/regressions/run_colormap_shadow.py" --cc "$(CC)" $(COLORMAP_SHADOW_ARGS)

test-colormap-shadow-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_colormap_shadow.py" --cc "$(CC)" --sanitize $(COLORMAP_SHADOW_ARGS)

.PHONY: test-colormap-shadow test-colormap-shadow-sanitize

# Guest RastPort fields written by the program: ordinary fixture in test, sanitizer optional.
RASTPORT_FIELDS_IN_ARGS ?=
test: test-rastport-fields-in test-rastport-fields-in-sanitize

test-rastport-fields-in:
	$(PYTHON) "$(TEST_DIR)/regressions/run_rastport_fields_in.py" --cc "$(CC)" $(RASTPORT_FIELDS_IN_ARGS)

test-rastport-fields-in-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_rastport_fields_in.py" --cc "$(CC)" --sanitize $(RASTPORT_FIELDS_IN_ARGS)

.PHONY: test-rastport-fields-in test-rastport-fields-in-sanitize

# The mode and font a 68k program's OpenScreen asks for.
OPENSCREEN_REQUEST_ARGS ?=
test: test-openscreen-request test-openscreen-request-sanitize

test-openscreen-request:
	$(PYTHON) "$(TEST_DIR)/regressions/run_openscreen_request.py" --cc "$(CC)" $(OPENSCREEN_REQUEST_ARGS)

test-openscreen-request-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_openscreen_request.py" --cc "$(CC)" --sanitize $(OPENSCREEN_REQUEST_ARGS)

.PHONY: test-openscreen-request test-openscreen-request-sanitize

# ASL requester shadows: ordinary fixture in test, sanitizer optional.
ASL_REQUESTER_ARGS ?=
test: test-asl-requester

test-asl-requester:
	$(PYTHON) "$(TEST_DIR)/regressions/run_asl_requester.py" --cc "$(CC)" $(ASL_REQUESTER_ARGS)

test-asl-requester-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_asl_requester.py" --cc "$(CC)" --sanitize $(ASL_REQUESTER_ARGS)

.PHONY: test-asl-requester test-asl-requester-sanitize

# Focused audio-open-key regression.
test: test-audio-open-key

test-audio-open-key:
	python3 regressions/run_audio_open_key.py --cc "$(CC)"

test-audio-open-key-sanitize:
	python3 regressions/run_audio_open_key.py --cc "$(CC)" --sanitize

.PHONY: test-audio-open-key test-audio-open-key-sanitize

# Focused audio-copied-requests regression.
test: test-audio-copied-requests

test-audio-copied-requests:
	python3 regressions/run_audio_copied_requests.py --cc "$(CC)"

test-audio-copied-requests-sanitize:
	python3 regressions/run_audio_copied_requests.py --cc "$(CC)" --sanitize

.PHONY: test-audio-copied-requests test-audio-copied-requests-sanitize

# Focused io-copied-requests regression.
test: test-io-copied-requests

test-io-copied-requests:
	python3 regressions/run_io_copied_requests.py --cc "$(CC)"

test-io-copied-requests-sanitize:
	python3 regressions/run_io_copied_requests.py --cc "$(CC)" --sanitize

.PHONY: test-io-copied-requests test-io-copied-requests-sanitize

# Focused audio-write-start-reply regression.
test: test-audio-write-start-reply

test-audio-write-start-reply:
	python3 regressions/run_audio_write_start_reply.py --cc "$(CC)"

test-audio-write-start-reply-sanitize:
	python3 regressions/run_audio_write_start_reply.py --cc "$(CC)" --sanitize

.PHONY: test-audio-write-start-reply test-audio-write-start-reply-sanitize

# Focused audio-paula-dma-enable regression.
test: test-audio-paula-dma-enable

test-audio-paula-dma-enable:
	python3 regressions/run_audio_paula_dma_enable.py --cc "$(CC)" --cxx "$(CXX)"

test-audio-paula-dma-enable-sanitize:
	python3 regressions/run_audio_paula_dma_enable.py --cc "$(CC)" --cxx "$(CXX)" --sanitize

.PHONY: test-audio-paula-dma-enable test-audio-paula-dma-enable-sanitize

# Focused audio-native-waitcycle regression.
test: test-audio-native-waitcycle

test-audio-native-waitcycle:
	python3 regressions/run_audio_native_waitcycle.py --cc "$(CC)" --fixture waitcycle

test-audio-native-waitcycle-sanitize:
	python3 regressions/run_audio_native_waitcycle.py --cc "$(CC)" --sanitize --fixture waitcycle

.PHONY: test-audio-native-waitcycle test-audio-native-waitcycle-sanitize

# Focused audio.device cycle-controls regression.
AUDIO_NATIVE_CYCLE_CONTROLS_ARGS ?=
test: test-audio-native-cycle-controls

test-audio-native-cycle-controls:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --fixture cycle-controls $(AUDIO_NATIVE_CYCLE_CONTROLS_ARGS)

test-audio-native-cycle-controls-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --sanitize --fixture cycle-controls $(AUDIO_NATIVE_CYCLE_CONTROLS_ARGS)

.PHONY: test-audio-native-cycle-controls test-audio-native-cycle-controls-sanitize

# Focused audio.device stop-start regression.
AUDIO_NATIVE_STOP_START_ARGS ?=
test: test-audio-native-stop-start

test-audio-native-stop-start:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --fixture stop-start $(AUDIO_NATIVE_STOP_START_ARGS)

test-audio-native-stop-start-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --sanitize --fixture stop-start $(AUDIO_NATIVE_STOP_START_ARGS)

.PHONY: test-audio-native-stop-start test-audio-native-stop-start-sanitize

# audio.device mixer and linked AHI output.
AUDIO_NATIVE_PERVOL_ARGS ?=
test: test-audio-native-pervol

test-audio-native-pervol:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --fixture pervol $(AUDIO_NATIVE_PERVOL_ARGS)

test-audio-native-pervol-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --sanitize --fixture pervol $(AUDIO_NATIVE_PERVOL_ARGS)

.PHONY: test-audio-native-pervol test-audio-native-pervol-sanitize

# Allocating opens use NOWAIT while the device semaphore is held.
AUDIO_OPEN_NOWAIT_ARGS ?=
test: test-audio-open-nowait

test-audio-open-nowait:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --fixture open-nowait $(AUDIO_OPEN_NOWAIT_ARGS)

test-audio-open-nowait-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --fixture open-nowait --sanitize $(AUDIO_OPEN_NOWAIT_ARGS)

.PHONY: test-audio-open-nowait test-audio-open-nowait-sanitize

# An interrupted cycle keeps its waiters across STOP and START.
AUDIO_STOP_WAITCYCLE_ARGS ?=
test: test-audio-stop-waitcycle

test-audio-stop-waitcycle:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --fixture stop-waitcycle $(AUDIO_STOP_WAITCYCLE_ARGS)

test-audio-stop-waitcycle-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_native_waitcycle.py" --cc "$(CC)" --fixture stop-waitcycle --sanitize $(AUDIO_STOP_WAITCYCLE_ARGS)

.PHONY: test-audio-stop-waitcycle test-audio-stop-waitcycle-sanitize

# Resubmitting a copied request after reusing its guest address.
AUDIO_COPY_OWNER_ARGS ?=

test-audio-copy-owner:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_copied_requests.py" --cc "$(CC)" --owner-reuse $(AUDIO_COPY_OWNER_ARGS)

test-audio-copy-owner-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_copied_requests.py" --cc "$(CC)" --owner-reuse --sanitize $(AUDIO_COPY_OWNER_ARGS)

.PHONY: test-audio-copy-owner test-audio-copy-owner-sanitize


# exec ReplyMsg ownership: delivery copies end with the reply, the program's own stay. Ordinary fixture in test, sanitizer optional.
REPLYMSG_OWNER_ARGS ?=
test: test-replymsg-owner

test-replymsg-owner:
	$(PYTHON) "$(TEST_DIR)/regressions/run_replymsg_owner.py" --cc "$(CC)" $(REPLYMSG_OWNER_ARGS)

test-replymsg-owner-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_replymsg_owner.py" --cc "$(CC)" --sanitize $(REPLYMSG_OWNER_ARGS)

.PHONY: test-replymsg-owner test-replymsg-owner-sanitize

# The reply port of the 68k IntuiMessage copy, and copies the program frees. Plain and sanitizer fixtures both in test.
INTUIMESSAGE_REPLY_PORT_ARGS ?=
test: test-intuimessage-reply-port test-intuimessage-reply-port-sanitize

test-intuimessage-reply-port:
	$(PYTHON) "$(TEST_DIR)/regressions/run_intuimessage_reply_port.py" --cc "$(CC)" $(INTUIMESSAGE_REPLY_PORT_ARGS)

test-intuimessage-reply-port-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_intuimessage_reply_port.py" --cc "$(CC)" --sanitize $(INTUIMESSAGE_REPLY_PORT_ARGS)

.PHONY: test-intuimessage-reply-port test-intuimessage-reply-port-sanitize

# exec Remove on the program's own lists : a node is unlinked where the program linked it, a native twin or not. Ordinary fixture in test, sanitizer optional.
REMOVE_GUEST_LINKS_ARGS ?=
test: test-remove-guest-links

test-remove-guest-links:
	$(PYTHON) "$(TEST_DIR)/regressions/run_remove_guest_links.py" --cc "$(CC)" $(REMOVE_GUEST_LINKS_ARGS)

test-remove-guest-links-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_remove_guest_links.py" --cc "$(CC)" --sanitize $(REMOVE_GUEST_LINKS_ARGS)

.PHONY: test-remove-guest-links test-remove-guest-links-sanitize

# MapRawKey: reconstruct the native event and bound the program's output buffer.
MAPRAWKEY_ARGS ?=
test: test-maprawkey test-maprawkey-sanitize

test-maprawkey:
	$(PYTHON) "$(TEST_DIR)/regressions/run_maprawkey.py" --cc "$(CC)" $(MAPRAWKEY_ARGS)

test-maprawkey-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_maprawkey.py" --cc "$(CC)" --sanitize $(MAPRAWKEY_ARGS)

.PHONY: test-maprawkey test-maprawkey-sanitize

# bsdsocket.library for 68k programs, TCP subset: ordinary fixture in test, sanitizer optional.

# IPv4 bsdsocket.library for 68k programs: ordinary fixtures in test, sanitizers optional.
SOCKET_BRIDGE_ARGS ?=
test: test-socket-bridge

test-socket-bridge:
	$(PYTHON) "$(TEST_DIR)/regressions/run_socket_bridge.py" --cc "$(CC)" $(SOCKET_BRIDGE_ARGS)

test-socket-bridge-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_socket_bridge.py" --cc "$(CC)" --sanitize $(SOCKET_BRIDGE_ARGS)

.PHONY: test-socket-bridge test-socket-bridge-sanitize

test: test-socket-descriptors

test-socket-descriptors:
	$(PYTHON) "$(TEST_DIR)/regressions/run_socket_descriptors.py" --cc "$(CC)" $(SOCKET_BRIDGE_ARGS)

test-socket-descriptors-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_socket_descriptors.py" --cc "$(CC)" --sanitize $(SOCKET_BRIDGE_ARGS)

.PHONY: test-socket-descriptors test-socket-descriptors-sanitize

test: test-socket-error-strings

test-socket-error-strings:
	$(PYTHON) "$(TEST_DIR)/regressions/run_socket_error_strings.py" --cc "$(CC)" $(SOCKET_BRIDGE_ARGS)

test-socket-error-strings-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_socket_error_strings.py" --cc "$(CC)" --sanitize $(SOCKET_BRIDGE_ARGS)

.PHONY: test-socket-error-strings test-socket-error-strings-sanitize

test: test-socket-netdb

test-socket-netdb:
	$(PYTHON) "$(TEST_DIR)/regressions/run_socket_netdb.py" --cc "$(CC)" $(SOCKET_BRIDGE_ARGS)

test-socket-netdb-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_socket_netdb.py" --cc "$(CC)" --sanitize $(SOCKET_BRIDGE_ARGS)

.PHONY: test-socket-netdb test-socket-netdb-sanitize

# DOS owned file-lock handle boundary: ordinary fixture in test, sanitizer optional.

# DOS file-lock handle boundary (owned and borrowed): ordinary fixture in test, sanitizer optional.

# DOS file-lock handle boundary (owned, borrowed and unmarked): ordinary fixture in test, sanitizer optional.
LOCK_BOUNDARY_ARGS ?=
test: test-lock-boundary

test-lock-boundary:
	$(PYTHON) "$(TEST_DIR)/regressions/run_lock_boundary.py" --cxx "$(CXX)" $(LOCK_BOUNDARY_ARGS)

test-lock-boundary-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_lock_boundary.py" --cxx "$(CXX)" --sanitize $(LOCK_BOUNDARY_ARGS)

.PHONY: test-lock-boundary test-lock-boundary-sanitize

# DOS MakeLink target translation in both plain and sanitizer modes.
MAKELINK_ARGS ?=
test: test-makelink test-makelink-sanitize

test-makelink:
	$(PYTHON) -B "$(TEST_DIR)/regressions/run_makelink.py" --cc "$(CC)" $(MAKELINK_ARGS)

test-makelink-sanitize:
	$(PYTHON) -B "$(TEST_DIR)/regressions/run_makelink.py" --cc "$(CC)" --sanitize $(MAKELINK_ARGS)

.PHONY: test-makelink test-makelink-sanitize

# Custom and CIA register behavior, timer IRQs and Paula I/O.
CHIPSET_BUS_ARGS ?=
test: test-chipset-bus
test-chipset-bus:
	$(PYTHON) "$(TEST_DIR)/regressions/run_chipset_bus.py" --cxx "$(CXX)" $(CHIPSET_BUS_ARGS)

test-chipset-bus-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_chipset_bus.py" --cxx "$(CXX)" --sanitize $(CHIPSET_BUS_ARGS)

test-paula-beginio:
	$(PYTHON) "$(TEST_DIR)/regressions/run_chipset_bus.py" --cxx "$(CXX)" --paula-only $(CHIPSET_BUS_ARGS)

test-paula-beginio-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_chipset_bus.py" --cxx "$(CXX)" --paula-only --sanitize $(CHIPSET_BUS_ARGS)

.PHONY: test-chipset-bus test-chipset-bus-sanitize test-paula-beginio test-paula-beginio-sanitize

# Per-program custom and CIA register access histogram.
CHIPSET_REGTRACE_ARGS ?=
test: test-chipset-regtrace
test-chipset-regtrace:
	$(PYTHON) "$(TEST_DIR)/regressions/run_chipset_regtrace.py" --cxx "$(CXX)" $(CHIPSET_REGTRACE_ARGS)

test-chipset-regtrace-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_chipset_regtrace.py" --cxx "$(CXX)" --sanitize $(CHIPSET_REGTRACE_ARGS)

.PHONY: test-chipset-regtrace test-chipset-regtrace-sanitize

# Blitter DMA and guest graphics queues.
CHIPSET_BLITTER_ARGS ?=
test: test-chipset-blitter
test-chipset-blitter:
	$(PYTHON) "$(TEST_DIR)/regressions/run_chipset_blitter.py" --cxx "$(CXX)" $(CHIPSET_BLITTER_ARGS)

test-chipset-blitter-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_chipset_blitter.py" --cxx "$(CXX)" --sanitize $(CHIPSET_BLITTER_ARGS)

.PHONY: test-chipset-blitter test-chipset-blitter-sanitize

# Chipset IRQ delivery on a real guest child CPU.
CHILD_IRQ_ARGS ?=
test: test-child-irq

test-child-irq:
	$(PYTHON) "$(TEST_DIR)/regressions/run_child_irq.py" --cc "$(CC)" --cxx "$(CXX)" $(CHILD_IRQ_ARGS)

test-child-irq-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_child_irq.py" --cc "$(CC)" --cxx "$(CXX)" --sanitize $(CHILD_IRQ_ARGS)

test-chipset-wait-arm:
	$(PYTHON) "$(TEST_DIR)/regressions/run_child_irq.py" --cc "$(CC)" --cxx "$(CXX)" $(CHILD_IRQ_ARGS) --suite wait-arm

test-chipset-wait-arm-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_child_irq.py" --cc "$(CC)" --cxx "$(CXX)" $(CHILD_IRQ_ARGS) --suite wait-arm --sanitize

.PHONY: test-child-irq test-child-irq-sanitize test-chipset-wait-arm test-chipset-wait-arm-sanitize

# The CPU driver must not unwind: AROS registers no unwind tables for it.
test: test-no-unwind

test-no-unwind:
	$(PYTHON) "$(TEST_DIR)/regressions/run_no_unwind.py"

.PHONY: test-no-unwind

# The profile the host asks of the engine.
ENGINE_PROFILE_ARGS ?=
test: test-engine-profile

test-engine-profile:
	$(PYTHON) "$(TEST_DIR)/regressions/run_engine_profile.py" --cc "$(CC)" $(ENGINE_PROFILE_ARGS)

test-engine-profile-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_engine_profile.py" --cc "$(CC)" --sanitize $(ENGINE_PROFILE_ARGS)

.PHONY: test-engine-profile test-engine-profile-sanitize

# Engine calls of other tasks while one is out in a host write with the lock released.
ENGINE_BUSY_ARGS ?=
test: test-engine-busy

test-engine-busy:
	$(PYTHON) "$(TEST_DIR)/regressions/run_engine_busy.py" --cc "$(CC)" --cxx "$(CXX)" $(ENGINE_BUSY_ARGS)

test-engine-busy-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_engine_busy.py" --cc "$(CC)" --cxx "$(CXX)" --sanitize $(ENGINE_BUSY_ARGS)

.PHONY: test-engine-busy test-engine-busy-sanitize

# SHADOW_OWNRP twin eviction on M68KEmu_HeapFree() and teardown cleanup.
OWNRP_FREED_ARGS ?=
test: test-ownrp-freed

test-ownrp-freed:
	$(PYTHON) "$(TEST_DIR)/regressions/run_ownrp_freed.py" --cc "$(CC)" $(OWNRP_FREED_ARGS)

test-ownrp-freed-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_ownrp_freed.py" --cc "$(CC)" --sanitize $(OWNRP_FREED_ARGS)

.PHONY: test-ownrp-freed test-ownrp-freed-sanitize
# The port of a guest Process, pr_MsgPort, for child and main Process.
PROCESS_PORT_ARGS ?=
test: test-process-port test-process-port-sanitize

test-process-port:
	$(PYTHON) "$(TEST_DIR)/regressions/run_process_port.py" --cc "$(CC)" $(PROCESS_PORT_ARGS)

test-process-port-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_process_port.py" --cc "$(CC)" --sanitize $(PROCESS_PORT_ARGS)

.PHONY: test-process-port test-process-port-sanitize
SETPOINTER_ARGS ?=
test: test-setpointer test-setpointer-sanitize

test-setpointer:
	$(PYTHON) "$(TEST_DIR)/regressions/run_setpointer.py" --cc "$(CC)" $(SETPOINTER_ARGS)

test-setpointer-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_setpointer.py" --cc "$(CC)" --sanitize $(SETPOINTER_ARGS)

.PHONY: test-setpointer test-setpointer-sanitize
# Native MsgPort twins when guest memory is freed and reused by another task.
PORT_TWIN_REUSE_ARGS ?=
test: test-port-twin-reuse

test-port-twin-reuse:
	$(PYTHON) "$(TEST_DIR)/regressions/run_port_twin_reuse.py" --cc "$(CC)" $(PORT_TWIN_REUSE_ARGS)

test-port-twin-reuse-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_port_twin_reuse.py" --cc "$(CC)" --sanitize $(PORT_TWIN_REUSE_ARGS)

.PHONY: test-port-twin-reuse test-port-twin-reuse-sanitize
# Pollable Intuition requesters.
BUILDEASYREQUEST_ARGS ?=
test: test-buildeasyrequest test-buildeasyrequest-sanitize

test-buildeasyrequest:
	$(PYTHON) "$(TEST_DIR)/regressions/run_buildeasyrequest.py" --cc "$(CC)" $(BUILDEASYREQUEST_ARGS)

test-buildeasyrequest-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_buildeasyrequest.py" --cc "$(CC)" --sanitize $(BUILDEASYREQUEST_ARGS)

.PHONY: test-buildeasyrequest test-buildeasyrequest-sanitize

# InitRequester must clear exactly the 68k Requester in both fixture modes.
INITREQUESTER_ARGS ?=
test: test-initrequester test-initrequester-sanitize

test-initrequester:
	$(PYTHON) "$(TEST_DIR)/regressions/run_initrequester.py" --cc "$(CC)" $(INITREQUESTER_ARGS)

test-initrequester-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_initrequester.py" --cc "$(CC)" --sanitize $(INITREQUESTER_ARGS)

.PHONY: test-initrequester test-initrequester-sanitize

# OpenWorkBench() returns a 68k Screen shadow rather than a raw native pointer.
OPENWORKBENCH_SHADOW_ARGS ?=
test: test-openworkbench-shadow test-openworkbench-shadow-sanitize

test-openworkbench-shadow:
	$(PYTHON) "$(TEST_DIR)/regressions/run_openworkbench_shadow.py" --cc "$(CC)" $(OPENWORKBENCH_SHADOW_ARGS)

test-openworkbench-shadow-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_openworkbench_shadow.py" --cc "$(CC)" --sanitize $(OPENWORKBENCH_SHADOW_ARGS)

.PHONY: test-openworkbench-shadow test-openworkbench-shadow-sanitize

# Classic Requester conversion and lifetime.
REQUEST_CLASSIC_ARGS ?=
test: test-request-classic test-request-classic-sanitize

test-request-classic:
	$(PYTHON) "$(TEST_DIR)/regressions/run_request_classic.py" --cc "$(CC)" $(REQUEST_CLASSIC_ARGS)

test-request-classic-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_request_classic.py" --cc "$(CC)" --sanitize $(REQUEST_CLASSIC_ARGS)

.PHONY: test-request-classic test-request-classic-sanitize

# ActivateGadget through the manual and generated thunk tables.
ACTIVATE_GADGET_ARGS ?=
test: test-activate-gadget test-activate-gadget-sanitize

test-activate-gadget:
	$(PYTHON) "$(TEST_DIR)/regressions/run_activate_gadget.py" --cc "$(CC)" $(ACTIVATE_GADGET_ARGS)

test-activate-gadget-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_activate_gadget.py" --cc "$(CC)" --sanitize $(ACTIVATE_GADGET_ARGS)

.PHONY: test-activate-gadget test-activate-gadget-sanitize

# String extension flags in gadget conversion and writeback.
STRING_EXTEND_FLAG_ARGS ?=
test: test-string-extend-flag

test-string-extend-flag:
	$(PYTHON) "$(TEST_DIR)/regressions/run_string_extend_flag.py" --cc "$(CC)" $(STRING_EXTEND_FLAG_ARGS)

test-string-extend-flag-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_string_extend_flag.py" --cc "$(CC)" --sanitize $(STRING_EXTEND_FLAG_ARGS)

.PHONY: test-string-extend-flag test-string-extend-flag-sanitize

BACKFILL_ARGS ?=
test: test-backfill test-backfill-sanitize

test-backfill:
	$(PYTHON) "$(TEST_DIR)/regressions/run_backfill.py" --cc "$(CC)" $(BACKFILL_ARGS)

test-backfill-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_backfill.py" --cc "$(CC)" --sanitize $(BACKFILL_ARGS)

.PHONY: test-backfill test-backfill-sanitize

# GadTools FreeMenus() on attached strips and explicit menustrips[] ownership.
MENU_STRIP_LIFECYCLE_ARGS ?=
test: test-menu-strip-lifecycle test-menu-strip-lifecycle-sanitize

test-menu-strip-lifecycle:
	$(PYTHON) "$(TEST_DIR)/regressions/run_menu_strip_lifecycle.py" --cc "$(CC)" $(MENU_STRIP_LIFECYCLE_ARGS)

test-menu-strip-lifecycle-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_menu_strip_lifecycle.py" --cc "$(CC)" --sanitize $(MENU_STRIP_LIFECYCLE_ARGS)

.PHONY: test-menu-strip-lifecycle test-menu-strip-lifecycle-sanitize

# Unit-0 timer.device AbortIO (io_Unit == NULL).
TIMER_UNIT0_ABORTIO_ARGS ?=
test: test-timer-unit0-abortio

test-timer-unit0-abortio:
	$(PYTHON) "$(TEST_DIR)/regressions/run_timer_unit0_abortio.py" --cc "$(CC)" $(TIMER_UNIT0_ABORTIO_ARGS)

test-timer-unit0-abortio-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_timer_unit0_abortio.py" --cc "$(CC)" --sanitize $(TIMER_UNIT0_ABORTIO_ARGS)

.PHONY: test-timer-unit0-abortio test-timer-unit0-abortio-sanitize

# diskfont AvailFonts buffer layout.
AVAILFONTS_ARGS ?=
test: test-availfonts test-availfonts-sanitize

test-availfonts:
	$(PYTHON) "$(TEST_DIR)/regressions/run_availfonts.py" --cc "$(CC)" $(AVAILFONTS_ARGS)

test-availfonts-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_availfonts.py" --cc "$(CC)" --sanitize $(AVAILFONTS_ARGS)

.PHONY: test-availfonts test-availfonts-sanitize

# diskfont NewFontContents: a copy the program can read.
NEWFONTCONTENTS_ARGS ?=
test: test-newfontcontents test-newfontcontents-sanitize

test-newfontcontents:
	$(PYTHON) "$(TEST_DIR)/regressions/run_newfontcontents.py" --cc "$(CC)" $(NEWFONTCONTENTS_ARGS)

test-newfontcontents-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_newfontcontents.py" --cc "$(CC)" --sanitize $(NEWFONTCONTENTS_ARGS)

.PHONY: test-newfontcontents test-newfontcontents-sanitize

# Intuition SetEditHook must not install a 68k program's hook in the native input task.
SETEDITHOOK_ARGS ?=
test: test-setedithook test-setedithook-sanitize

test-setedithook:
	$(PYTHON) "$(TEST_DIR)/regressions/run_setedithook.py" --cc "$(CC)" $(SETEDITHOOK_ARGS)

test-setedithook-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_setedithook.py" --cc "$(CC)" --sanitize $(SETEDITHOOK_ARGS)

.PHONY: test-setedithook test-setedithook-sanitize

# Screens opened on the program's own BitMap: ordinary and sanitizer fixture in test.
SCREEN_CUSTOM_BITMAP_ARGS ?=
test: test-screen-custom-bitmap test-screen-custom-bitmap-sanitize

test-screen-custom-bitmap:
	$(PYTHON) "$(TEST_DIR)/regressions/run_screen_custom_bitmap.py" --cc "$(CC)" $(SCREEN_CUSTOM_BITMAP_ARGS)

test-screen-custom-bitmap-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_screen_custom_bitmap.py" --cc "$(CC)" --sanitize $(SCREEN_CUSTOM_BITMAP_ARGS)

.PHONY: test-screen-custom-bitmap test-screen-custom-bitmap-sanitize

# GELS calls from a 68k program: run the ordinary and sanitized fixtures in test.
GELS_PROGRAM_ARGS ?=
test: test-gels-program test-gels-program-sanitize

test-gels-program:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gels_program.py" --cc "$(CC)" $(GELS_PROGRAM_ARGS)

test-gels-program-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_gels_program.py" --cc "$(CC)" --sanitize $(GELS_PROGRAM_ARGS)

.PHONY: test-gels-program test-gels-program-sanitize

# An audio request stays marked while Paula attaches.
AUDIO_PAULA_ATTACH_MARK_ARGS ?=
test: test-audio-paula-attach-mark

test-audio-paula-attach-mark:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_paula_attach_mark.py" --cc "$(CC)" $(AUDIO_PAULA_ATTACH_MARK_ARGS)

test-audio-paula-attach-mark-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_audio_paula_attach_mark.py" --cc "$(CC)" --sanitize $(AUDIO_PAULA_ATTACH_MARK_ARGS)

.PHONY: test-audio-paula-attach-mark test-audio-paula-attach-mark-sanitize

# Task trap fields and tc_TrapCode exception dispatch.
TRAPCODE_ARGS ?=
test: test-trapcode

test-trapcode:
	$(PYTHON) "$(TEST_DIR)/regressions/run_trapcode.py" --cc "$(CC)" --cxx "$(CXX)" $(TRAPCODE_ARGS)

test-trapcode-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_trapcode.py" --cc "$(CC)" --cxx "$(CXX)" --sanitize $(TRAPCODE_ARGS)

.PHONY: test-trapcode test-trapcode-sanitize

# Task trap allocation and the Exec AllocTrap/FreeTrap thunks.
TRAPALLOC_ARGS ?=
test: test-trapalloc

test-trapalloc:
	$(PYTHON) "$(TEST_DIR)/regressions/run_trapalloc.py" --cc "$(CC)" $(TRAPALLOC_ARGS)

test-trapalloc-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_trapalloc.py" --cc "$(CC)" --sanitize $(TRAPALLOC_ARGS)

.PHONY: test-trapalloc test-trapalloc-sanitize

# Device IORequest task-end drain and context cleanup.
DEVICE_IOREQS_CLEANUP_ARGS ?=
test: test-device-ioreqs-cleanup

test-device-ioreqs-cleanup:
	$(PYTHON) "$(TEST_DIR)/regressions/run_device_ioreqs_cleanup.py" --cc "$(CC)" $(DEVICE_IOREQS_CLEANUP_ARGS)

test-device-ioreqs-cleanup-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_device_ioreqs_cleanup.py" --cc "$(CC)" --sanitize $(DEVICE_IOREQS_CLEANUP_ARGS)

.PHONY: test-device-ioreqs-cleanup test-device-ioreqs-cleanup-sanitize

# input.device CloseDevice() checks its request again after removing its handlers.
INPUT_CLOSE_DRAIN_RACE_ARGS ?=
test: test-input-close-drain-race

test-input-close-drain-race:
	$(PYTHON) "$(TEST_DIR)/regressions/run_input_close_drain_race.py" --cc "$(CC)" $(INPUT_CLOSE_DRAIN_RACE_ARGS)

test-input-close-drain-race-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_input_close_drain_race.py" --cc "$(CC)" --sanitize $(INPUT_CLOSE_DRAIN_RACE_ARGS)

.PHONY: test-input-close-drain-race test-input-close-drain-race-sanitize

# Intuition window, screen and prop hooks.
test: test-intuition-callbacks

test-intuition-callbacks:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" intuition --cc "$(CC)"

test-intuition-callbacks-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" intuition --cc "$(CC)" --sanitize

.PHONY: test-intuition-callbacks test-intuition-callbacks-sanitize

# Layer backfill and shape hooks.
test: test-layers-callbacks

test-layers-callbacks:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" layers --cc "$(CC)"

test-layers-callbacks-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" layers --cc "$(CC)" --sanitize

.PHONY: test-layers-callbacks test-layers-callbacks-sanitize

# DOS shell exit and scan hooks and locale date input.
test: test-dos-callbacks

test-dos-callbacks:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" dos --cc "$(CC)"

test-dos-callbacks-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" dos --cc "$(CC)" --sanitize

.PHONY: test-dos-callbacks test-dos-callbacks-sanitize

# Exec task entry points and AVL comparisons.
test: test-exec-callbacks

test-exec-callbacks:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" exec --cc "$(CC)"

test-exec-callbacks-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" exec --cc "$(CC)" --sanitize

.PHONY: test-exec-callbacks test-exec-callbacks-sanitize

# Graphics and cybergraphics callbacks.
test: test-graphics-callbacks

test-graphics-callbacks:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" graphics --cc "$(CC)"

test-graphics-callbacks-sanitize:
	$(PYTHON) "$(TEST_DIR)/regressions/run_callbacks.py" graphics --cc "$(CC)" --sanitize

.PHONY: test-graphics-callbacks test-graphics-callbacks-sanitize
