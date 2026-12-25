# Host-Linux build of every UnixMixt app, library and library test app.
#
# The RP2350 builds use the xPack cross compilers and the .ELF loader; this
# Makefile builds the same sources with the host C/C++ compilers and the
# unix_host.h shim.  It is a portability gate, not a replacement for the
# board build.
#
#   make            # build all host apps and libraries into build/host/
#   make test       # build and run the complete host test suite
#   make clean

ROOT      := $(abspath ../../..)
BUILD     ?= $(ROOT)/build/host
BIN       := $(BUILD)/bin
LIB       := $(BUILD)/lib
OBJ       := $(BUILD)/obj

CC        ?= gcc
CXX       ?= g++
CFLAGS    ?= -O2 -std=gnu11 -Wall -Wextra -pthread
CXXFLAGS  ?= -O2 -std=gnu++20 -Wall -Wextra -pthread
LDFLAGS   ?=
LDLIBS    ?=
HOST_RPATH := -Wl,-rpath,$(LIB) -Wl,--no-as-needed

A         := $(ROOT)/tests/rp2350-unix-lite/apps
ARV       := $(ROOT)/tests/rp2350-unix-lite/apps_rv
M         := $(ROOT)/tests/rp2350-unix-mixt
LIBS      := $(M)/libs

BUILTIN_C := case cons hello prod quiet smpapp vmem
BUILTIN_RV_C := case_rv cons_rv hello_rv prod_rv quiet_rv smpapp_rv vmem_rv

APP_BINS := \
  $(addprefix $(BIN)/,$(BUILTIN_C) $(BUILTIN_RV_C)) \
  $(BIN)/big $(BIN)/huge $(BIN)/calc $(BIN)/cppdemo $(BIN)/cppeh $(BIN)/fmap \
  $(BIN)/bigcpp $(BIN)/oper $(BIN)/tpc $(BIN)/tsnd $(BIN)/trcv \
  $(BIN)/mat_arm $(BIN)/mat_rv $(BIN)/smp_mat_cpp \
  $(BIN)/shm_cpp_prod_arm $(BIN)/shm_cpp_cons_riscv $(BIN)/uosapi $(BIN)/files

LIB_SOS := \
  $(LIB)/libfmiface.so $(LIB)/libmylib1.so $(LIB)/libmylib2.so \
  $(LIB)/libprov.so $(LIB)/libcons.so $(LIB)/libshc.so $(LIB)/libcbk.so \
  $(LIB)/libc1.so $(LIB)/libc2.so $(LIB)/libcpp3.so $(LIB)/libcppeh.so \
  $(LIB)/libehx.so $(LIB)/libcppsh.so $(LIB)/libshp.so $(LIB)/libshq.so \
  $(LIB)/libm_guest.so $(LIB)/libunixmixt_libc_host.so $(LIB)/libalt1.so $(LIB)/libalt2.so

LIB_TEST_APPS := \
  $(BIN)/myl $(BIN)/pc $(BIN)/cyc $(BIN)/eh $(BIN)/sh \
  $(BIN)/sa $(BIN)/sb $(BIN)/cb $(BIN)/shx $(BIN)/nl $(BIN)/alt

.PHONY: all test clean
all: $(APP_BINS) $(LIB_SOS) $(LIB_TEST_APPS)

test: all
	python3 $(M)/host/run_host_tests.py --build-dir $(BUILD)

$(BIN) $(LIB) $(OBJ):
	mkdir -p $@

# ---- built-in apps (both ISAs' copies) --------------------------------
define host_c_app
$(BIN)/$(1): $(2) $(M)/host/unix_host.h | $(BIN)
	$$(CC) $$(CFLAGS) $$(LDFLAGS) $$< $$(LDLIBS) -o $$@
endef

$(foreach n,$(BUILTIN_C),$(eval $(call host_c_app,$(n),$(A)/$(n).c)))
$(foreach n,$(BUILTIN_RV_C),$(eval $(call host_c_app,$(n),$(ARV)/$(n).c)))

# ---- standalone example apps ------------------------------------------
$(BIN)/big: $(M)/big/big.c $(BUILD)/big_gen.c $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $(M)/big/big.c $(BUILD)/big_gen.c $(LDLIBS) -o $@

$(BUILD)/big_gen.c: $(M)/big/gen.py | $(BUILD)
	python3 $(M)/big/gen.py $@

$(BIN)/huge: $(M)/huge/huge.c $(BUILD)/huge_gen.c $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $(M)/huge/huge.c $(BUILD)/huge_gen.c $(LDLIBS) -o $@

$(BUILD)/huge_gen.c: $(M)/huge/gen.py | $(BUILD)
	python3 $(M)/huge/gen.py $@

$(BIN)/calc: $(M)/calc/calc.c $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@

$(BIN)/cppdemo: $(M)/cppdemo/cppdemo.cpp $(M)/host/unix_host.h | $(BIN)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@

$(BIN)/cppeh: $(M)/cppeh/cppeh.cpp $(M)/host/unix_host.h | $(BIN)
	$(CXX) $(CXXFLAGS) -fexceptions -frtti $(LDFLAGS) $< $(LDLIBS) -o $@

$(BIN)/fmap: $(M)/fmap/fmap.c $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@

# bigcpp: the C++ app and its three shared libraries (.so here, .lib on
# the board).
BC     := $(M)/bigcpp
BC_APP := $(addprefix $(BC)/,main.cpp scripts.cpp interp.cpp data.cpp text.cpp num.cpp)
$(LIB)/libbc%.so: $(BC)/lib/bc%.cpp $(BC)/bc.h | $(LIB)
	$(CXX) $(CXXFLAGS) -fPIC -shared $< -o $@

$(BIN)/bigcpp: $(BC_APP) $(BC)/bc.h $(BC)/bigcpp.h $(BC)/containers.h $(M)/host/unix_host.h \
  $(LIB)/libbcsha.so $(LIB)/libbclz.so $(LIB)/libbcmath.so | $(BIN)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $(BC_APP) -L$(LIB) $(HOST_RPATH) -lbcsha -lbclz -lbcmath $(LDLIBS) -o $@

$(BIN)/oper: $(M)/oper/oper.cpp $(M)/host/unix_host.h | $(BIN)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@

$(BIN)/tpc: $(M)/tpc/tpc.c $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@

$(BIN)/tsnd: $(M)/tpc-split/tpc_split.c $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) -DTPCS_SENDER $(LDFLAGS) $< $(LDLIBS) -o $@

$(BIN)/trcv: $(M)/tpc-split/tpc_split.c $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@

$(BIN)/mat_arm: $(M)/solver/mat_arm.c $(M)/solver/mat_common.h $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $(M)/solver/mat_arm.c $(LDLIBS) -o $@

$(BIN)/mat_rv: $(M)/solver/mat_rv.c $(M)/solver/mat_common.h $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $(M)/solver/mat_rv.c $(LDLIBS) -o $@

$(BIN)/smp_mat_cpp: $(M)/solver/smp_mat_cpp.cpp $(M)/solver/mat_common.h $(M)/host/unix_host.h | $(BIN)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $(M)/solver/smp_mat_cpp.cpp $(LDLIBS) -o $@

$(BIN)/shm_cpp_prod_arm: $(M)/shm_cpp/prod.cpp $(M)/shm_cpp/shm_cpp.h $(M)/host/unix_host.h | $(BIN)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $(M)/shm_cpp/prod.cpp $(LDLIBS) -o $@

$(BIN)/shm_cpp_cons_riscv: $(M)/shm_cpp/cons.cpp $(M)/shm_cpp/shm_cpp.h $(M)/host/unix_host.h | $(BIN)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $(M)/shm_cpp/cons.cpp $(LDLIBS) -o $@

$(BIN)/uosapi: $(M)/uosapi/uosapi.cpp $(M)/host/unix_host.h | $(BIN)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@

$(BIN)/files: $(M)/files/files.c $(M)/host/unix_host.h | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $< $(LDLIBS) -o $@

# ---- host shared libraries (fixtures) ---------------------------------
$(LIB)/libfmiface.so: $(LIBS)/fmiface/fmiface.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared -I$(LIBS)/include $< -o $@

$(LIB)/libmylib1.so: $(LIBS)/mylib1/mylib1.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared -I$(LIBS)/mylib1 -I$(LIBS)/include $< -lm -o $@

$(LIB)/libmylib2.so: $(LIBS)/mylib2/mylib2.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared -I$(LIBS)/mylib2 -I$(LIBS)/include $< -o $@

$(LIB)/libprov.so: $(LIBS)/libprov/libprov.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared -I$(LIBS)/libprov $< -o $@

$(LIB)/libcons.so: $(LIBS)/libcons/libcons.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared -I$(LIBS)/libcons $< -o $@

$(LIB)/libshc.so: $(LIBS)/shared/shc.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared $< -o $@

$(LIB)/libcbk.so: $(LIBS)/cbk/cbk.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared $< -o $@

$(LIB)/libc1.so: $(LIBS)/c1/c1.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared -I$(LIBS)/c1 -I$(LIBS)/include $< -o $@

$(LIB)/libc2.so: $(LIBS)/c2/c2.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared -I$(LIBS)/c2 -I$(LIBS)/include $< -o $@

$(LIB)/libcpp3.so: $(LIBS)/cpp3/cpp3.cpp | $(LIB)
	$(CXX) $(CXXFLAGS) -fPIC -shared -I$(LIBS)/cpp3 -I$(LIBS)/include $< -lm -o $@

$(LIB)/libcppeh.so: $(LIBS)/libcppeh/src/cppeh.cpp | $(LIB)
	$(CXX) $(CXXFLAGS) -fexceptions -frtti -fPIC -shared -I$(LIBS)/libcppeh/include $< -o $@

$(LIB)/libehx.so: $(LIBS)/ehx/ehx-catch.cpp | $(LIB)
	$(CXX) $(CXXFLAGS) -fexceptions -frtti -fPIC -shared -I$(LIBS)/libcppeh/include $< -o $@

$(LIB)/libcppsh.so: $(LIBS)/libcppsh/src/cppsh-api.cpp $(LIBS)/libcppsh/src/widget.cpp | $(LIB)
	$(CXX) $(CXXFLAGS) -fPIC -shared -I$(LIBS)/libcppsh/include $^ -o $@

$(LIB)/libshp.so: $(LIBS)/shared/shp.cpp | $(LIB)
	$(CXX) $(CXXFLAGS) -fPIC -shared $< -o $@

$(LIB)/libshq.so: $(LIBS)/shared/shq.cpp | $(LIB)
	$(CXX) $(CXXFLAGS) -fPIC -shared $< -o $@

# Target's libm wrapper (its errno word): on Linux glibc supplies libm and
# errno; building the file keeps the library source in the host gate.
$(LIB)/libm_guest.so: $(LIBS)/m/m.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared $< -o $@

# Target's newlib syscall shim is excluded on Linux (the source has an
# empty host branch); host apps use the system libc, tested by nl.c.
$(LIB)/libunixmixt_libc_host.so: $(LIBS)/libc/sys.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared $< -o $@

# ---- library test apps ------------------------------------------------
$(BIN)/myl: $(LIBS)/myl.c $(LIBS)/check.h $(M)/host/unix_host.h \
  $(LIB)/libfmiface.so $(LIB)/libmylib1.so $(LIB)/libmylib2.so | $(BIN)
	$(CC) $(CFLAGS) -I$(LIBS) $(LDFLAGS) $(LIBS)/myl.c -L$(LIB) $(HOST_RPATH) \
	  -lfmiface -lmylib1 -lmylib2 -lm $(LDLIBS) -o $@

$(LIB)/libalt%.so: $(LIBS)/alt/alt%.c | $(LIB)
	$(CC) $(CFLAGS) -fPIC -shared $< -o $@

# alt: linked with alt1 (on the board, exec -l chooses alt1 or alt2).
$(BIN)/alt: $(LIBS)/alt.c $(M)/host/unix_host.h $(LIB)/libalt1.so | $(BIN)
	$(CC) $(CFLAGS) $(LDFLAGS) $(LIBS)/alt.c -L$(LIB) $(HOST_RPATH) -lalt1 $(LDLIBS) -o $@

$(BIN)/pc: $(LIBS)/pc.c $(LIBS)/check.h $(M)/host/unix_host.h \
  $(LIB)/libcons.so $(LIB)/libprov.so | $(BIN)
	$(CC) $(CFLAGS) -I$(LIBS) $(LDFLAGS) $(LIBS)/pc.c -L$(LIB) $(HOST_RPATH) \
	  -lcons -lprov $(LDLIBS) -o $@

$(OBJ)/cyc.o: $(LIBS)/cyc.c $(LIBS)/check.h $(M)/host/unix_host.h | $(OBJ)
	$(CC) $(CFLAGS) -I$(LIBS) -c $< -o $@
$(BIN)/cyc: $(OBJ)/cyc.o $(LIB)/libfmiface.so $(LIB)/libc1.so $(LIB)/libc2.so $(LIB)/libcpp3.so | $(BIN)
	$(CXX) $< -L$(LIB) $(HOST_RPATH) -lfmiface -lc1 -lc2 -lcpp3 -lm $(LDLIBS) -o $@

$(OBJ)/eh.o: $(LIBS)/eh.c $(LIBS)/check.h $(M)/host/unix_host.h | $(OBJ)
	$(CC) $(CFLAGS) -I$(LIBS) -c $< -o $@
$(BIN)/eh: $(OBJ)/eh.o $(LIB)/libcppeh.so $(LIB)/libehx.so | $(BIN)
	$(CXX) $< -L$(LIB) $(HOST_RPATH) -lcppeh -lehx $(LDLIBS) -o $@

$(OBJ)/sh.o: $(LIBS)/sh.c $(LIBS)/check.h $(M)/host/unix_host.h | $(OBJ)
	$(CC) $(CFLAGS) -I$(LIBS) -c $< -o $@
$(BIN)/sh: $(OBJ)/sh.o $(LIB)/libcppsh.so | $(BIN)
	$(CXX) $< -L$(LIB) $(HOST_RPATH) -lcppsh $(LDLIBS) -o $@

$(BIN)/sa: $(LIBS)/sa.cpp $(LIBS)/check.h $(M)/host/unix_host.h \
  $(LIB)/libshp.so $(LIB)/libshq.so | $(BIN)
	$(CXX) $(CXXFLAGS) -I$(LIBS) $(LDFLAGS) $< -L$(LIB) $(HOST_RPATH) -lshp -lshq $(LDLIBS) -o $@

$(BIN)/sb: $(LIBS)/sb.cpp $(LIBS)/check.h $(M)/host/unix_host.h \
  $(LIB)/libshp.so $(LIB)/libshc.so | $(BIN)
	$(CXX) $(CXXFLAGS) -I$(LIBS) $(LDFLAGS) $< -L$(LIB) $(HOST_RPATH) -lshp -lshc $(LDLIBS) -o $@

$(BIN)/cb: $(LIBS)/cb.c $(LIBS)/check.h $(M)/host/unix_host.h \
  $(LIB)/libcbk.so $(LIB)/libshc.so | $(BIN)
	$(CC) $(CFLAGS) -I$(LIBS) -rdynamic $(LDFLAGS) $< -L$(LIB) $(HOST_RPATH) \
	  -lcbk -lshc $(LDLIBS) -o $@

$(BIN)/shx: $(LIBS)/shx.c $(LIBS)/check.h $(M)/host/unix_host.h \
  $(LIB)/libshc.so | $(BIN)
	$(CC) $(CFLAGS) -I$(LIBS) $(LDFLAGS) $< -L$(LIB) $(HOST_RPATH) \
	  -lshc $(LDLIBS) -o $@

$(BIN)/nl: $(LIBS)/nl.c | $(BIN)
	$(CC) $(CFLAGS) -D_GNU_SOURCE $(LDFLAGS) $< $(LDLIBS) -o $@

clean:
	rm -rf $(BUILD)
