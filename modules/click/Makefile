# OSv module: Click Modular Router integrated with the OSv network stack.
#
# Builds:
#   libosvnet.so - raw L2 access to OSv interfaces (include/osvnet.h)
#   click        - Click userlevel driver with the OSv elements
#                  (FromOSvDevice, ToOSvDevice, ToOSvHost, FromOSvHost)
#
# CLICK_SRC points to the Click source tree (default: ../click next to the
# OSv tree, the click-on-osv layout).  Set CLICK_CONFIGURE_FLAGS to add
# configure options.

include ../common.gmk

module_out := $(out)/modules/click
CLICK_SRC ?= $(abspath $(src)/../click)
CLICK_BUILD := $(module_out)/click-build
CLICK_CONFIGURE_FLAGS ?=
# Kept in a variable: $(call quiet, ...) would split on the comma of -Wl,
# -z now: resolve every symbol at load time.  osvnet code runs on the driver's
# receive thread and inside wait_until() predicates, where preemption may be
# off; a lazy PLT lookup there fails (assert in elf::resolve_pltgot).
OSVNET_LDFLAGS := -shared -Wl,-z,now
CLICK_LDFLAGS := -shared -L$(module_out) -Wl,--no-as-needed -losvnet

CXXFLAGS = -g -Wall -O2 -fPIC -std=$(conf_cxx_level) -D __BSD_VISIBLE=1 -D _KERNEL=1 $(COMMON)

module: $(module_out)/libosvnet.so $(module_out)/click usr.manifest

$(module_out)/osvnet.o: osvnet.cc include/osvnet.h
	$(call very-quiet, mkdir -p $(module_out))
	$(call quiet, $(CXX) $(CXXFLAGS) -c -o $@ $<, CXX osvnet.cc)

$(module_out)/libosvnet.so: $(module_out)/osvnet.o
	$(call quiet, $(CXX) $(CXXFLAGS) $(OSVNET_LDFLAGS) -o $@ $^, LINK libosvnet.so)

# Click is configured out of tree, so the source tree stays clean.
$(CLICK_BUILD)/config.status: $(CLICK_SRC)/configure
	$(call very-quiet, mkdir -p $(CLICK_BUILD))
	$(call quiet, cd $(CLICK_BUILD) && OSV_SDK=$(src) $(CLICK_SRC)/configure \
		--enable-userlevel --disable-linuxmodule --disable-bsdmodule \
		--enable-user-multithread --enable-osv --enable-local --enable-wifi \
		--disable-dpdk --disable-netmap --disable-pcap \
		CFLAGS="-O2 -fPIC" CXXFLAGS="-O2 -fPIC" \
		$(CLICK_CONFIGURE_FLAGS) > $(module_out)/click-configure.log 2>&1 \
		|| { tail -30 $(module_out)/click-configure.log; exit 1; }, CONFIGURE click)

# AUTOCONF=: keeps Click's Makefile from regenerating the committed configure
# when a fresh checkout leaves configure.in with a newer timestamp (it would
# use the host's autoconf and then rerun configure).
CLICK_MAKE := OSV_SDK=$(src) $(MAKE) AUTOCONF=:

$(module_out)/click: $(CLICK_BUILD)/config.status $(module_out)/libosvnet.so FORCE
	$(call quiet, { $(CLICK_MAKE) -C $(CLICK_BUILD) elemlist && \
		$(CLICK_MAKE) -C $(CLICK_BUILD)/userlevel click \
		LDFLAGS="$(CLICK_LDFLAGS)"; } > $(module_out)/click-build.log 2>&1 \
		|| { grep -E "error|Error" $(module_out)/click-build.log | head -30; exit 1; }, MAKE click)
	$(call very-quiet, cp -f $(CLICK_BUILD)/userlevel/click $@)

# Example functions installed in /click_confs.  Default: the click_confs
# directory of click-on-osv (next to the OSv tree).
CLICK_CONFS_DIRS ?= $(wildcard $(abspath $(src)/../click_confs))
CLICK_CONFS := $(wildcard $(addsuffix /*.click,$(CLICK_CONFS_DIRS)))

usr.manifest: FORCE
	@echo " MANIFEST click"
	@echo "/usr/lib/libosvnet.so: $(module_out)/libosvnet.so" > $@
	@echo "/click: $(module_out)/click" >> $@
	@$(foreach f,$(CLICK_CONFS),echo "/click_confs/$(notdir $(f)): $(f)" >> $@;) true

FORCE:

clean:
	-rm -rf $(module_out) usr.manifest

.PHONY: module clean FORCE
