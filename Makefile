# clusterhud - host build (the head-unit build is build.sh).
#
# Sources are found by directory wildcards: a new file in a package's directory
# needs no edit here. C++ files (*.cpp) are built with no exceptions / RTTI and
# linked in when present.
#
#   make              service, client library (static and shared), drawing helper library, tools
#   make test         everything, then tests/run.sh
#   make WITH="most ric pip"   compile those real back ends in (null leaves the list)
#   make WITH=most NULL=1      ... and keep the null back end in the list as well
#   make OUT=out/host-most WITH=most   build into another directory (nothing of out/host is touched)
#   make clean                 removes $(OUT)
#
# Changing WITH or NULL rebuilds every object (they carry the CHS_WITH_* defines): a stamp file in the object directory holds the
# configuration of the last build and is rewritten only when it differs.

CC   ?= cc
CXX  ?= c++
AR   ?= ar

OUT      ?= out/host
OBJ      := $(OUT)/obj

SRC_SVC     := src/svc
SRC_CLIENT  := src/client
SRC_PROFILE := src/profile
SRC_MAN     := src/maneuver
SRC_RENDER  := src/render
SRC_DRAW    := src/draw
SRC_NULL    := src/backend/null
SRC_BACKEND := src/backend
TOOLS_DIR   := tools

# real back ends, directory per name, enabled with WITH=
BE_most := src/backend/most_hudterm
BE_ric  := src/backend/someip_ric
BE_pip  := src/backend/someip_pip
WITH    ?=
NULL    ?=

DEFS     := -DCHS_HOST $(foreach w,$(WITH),-DCHS_WITH_$(shell echo $(w) | tr a-z A-Z)) $(if $(NULL),-DCHS_WITH_NULL)
INCS     := -Iinclude -Isrc/proto -Isrc/backend -Isrc/svc
CFLAGS   ?= -O1 -g
CXXFLAGS ?= -O1 -g
WARN     := -Wall -Wextra -Werror
ALL_CFLAGS   := -std=gnu99 $(WARN) $(DEFS) $(INCS) $(CFLAGS)
ALL_CXXFLAGS := -std=gnu++11 $(WARN) -fno-exceptions -fno-rtti $(DEFS) $(INCS) $(CXXFLAGS)
LDLIBS   ?=

c_in   = $(wildcard $(1)/*.c)
cpp_in = $(wildcard $(1)/*.cpp)

# service: core (not the QNX main) + backends list + null + real back ends asked for + profiles + maneuvers + fitting (src/render).
# The service never links src/draw: that is the app-side helper library (include/clusterhud_draw.h).
SVC_C := $(filter-out $(SRC_SVC)/main_preload.c,$(call c_in,$(SRC_SVC))) \
         src/backend/backends_host.c $(call c_in,$(SRC_NULL)) \
         $(call c_in,$(SRC_PROFILE)) $(call c_in,$(SRC_MAN)) $(call c_in,$(SRC_RENDER)) \
         $(foreach w,$(WITH),$(call c_in,$(BE_$(w))))
SVC_CPP := $(strip $(call cpp_in,$(SRC_RENDER)) $(foreach w,$(WITH),$(call cpp_in,$(BE_$(w)))))

LIB_C := $(strip $(call c_in,$(SRC_CLIENT)) $(call c_in,$(SRC_MAN)))

# the drawing helper library libclusterhud-draw.a: whatever src/draw holds (C and C++)
DRAW_C   := $(call c_in,$(SRC_DRAW))
DRAW_CPP := $(call cpp_in,$(SRC_DRAW))

TOOL_SRC  := $(call c_in,$(TOOLS_DIR))
TOOL_BIN  := $(patsubst $(TOOLS_DIR)/%.c,$(OUT)/%,$(TOOL_SRC))

obj_c   = $(patsubst %.c,$(OBJ)/%.o,$(1))
obj_cpp = $(patsubst %.cpp,$(OBJ)/%.o,$(1))

SVC_OBJ := $(call obj_c,$(SVC_C)) $(call obj_cpp,$(SVC_CPP))
LIB_OBJ := $(call obj_c,$(LIB_C))
DRAW_OBJ := $(call obj_c,$(DRAW_C)) $(call obj_cpp,$(DRAW_CPP))
DRAW_LIB := $(OUT)/libclusterhud-draw.a

# C++ objects need the C++ driver to link (runtime library)
SVC_LINK := $(if $(SVC_CPP),$(CXX),$(CC))

.DEFAULT_GOAL := all
.PHONY: all test clean FORCE
FORCE:

# the configuration the objects were built with; the file changes only when it differs
CFG_STAMP := $(OBJ)/.cfg
$(CFG_STAMP): FORCE
	@mkdir -p $(dir $@)
	@echo 'WITH=$(WITH) NULL=$(NULL) CC=$(CC) CXX=$(CXX) CFLAGS=$(CFLAGS)' | cmp -s - $@ || echo 'WITH=$(WITH) NULL=$(NULL) CC=$(CC) CXX=$(CXX) CFLAGS=$(CFLAGS)' > $@

all: $(if $(wildcard $(SRC_SVC)/main_host.c),$(OUT)/clusterhud-svc) $(if $(LIB_C),$(OUT)/libclusterhud.a $(OUT)/libclusterhud.so) $(if $(DRAW_OBJ),$(DRAW_LIB)) $(if $(LIB_C),$(TOOL_BIN))

$(OUT)/clusterhud-svc: $(SVC_OBJ) $(CFG_STAMP)
	@mkdir -p $(dir $@)
	$(SVC_LINK) -o $@ $(SVC_OBJ) $(LDLIBS)

$(OUT)/libclusterhud.a: $(LIB_OBJ)
	@mkdir -p $(dir $@)
	rm -f $@
	$(AR) rcs $@ $^

# The client as a shared library, for apps that dlopen libclusterhud.so (as on the unit) and want the same in their host tests
# (iDriveDeck's ShiftDeck worker). Its own objects, built position-independent; the names are those of include/clusterhud.h.
LIB_PIC_OBJ := $(patsubst %.c,$(OBJ)/pic/%.o,$(LIB_C))
$(OBJ)/pic/%.o: %.c $(CFG_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -fPIC -MMD -MP -c -o $@ $<

$(OUT)/libclusterhud.so: $(LIB_PIC_OBJ)
	@mkdir -p $(dir $@)
	$(CC) -shared -o $@ $^ $(LDLIBS)

$(DRAW_LIB): $(DRAW_OBJ)
	@mkdir -p $(dir $@)
	rm -f $@
	$(AR) rcs $@ $^

# Tools link the library and nothing else. A tool that needs more names it in a target-specific variable pair:
#   $(OUT)/<tool>: TOOL_EXTRA := <objects>     built and linked in ($(OBJ)/src/... paths)
#   $(OUT)/<tool>: TOOL_LD    := $(CXX)        the linker driver, when one of them is C++
# and a prerequisite line for the objects, as most_trace below does.
TOOL_EXTRA :=
TOOL_LD    := $(CC)
$(OUT)/%: $(TOOLS_DIR)/%.c $(OUT)/libclusterhud.a
	@mkdir -p $(dir $@) $(OBJ)/tools
	$(CC) $(ALL_CFLAGS) -c -o $(OBJ)/tools/$*.o $<
	$(TOOL_LD) -o $@ $(OBJ)/tools/$*.o $(TOOL_EXTRA) $(OUT)/libclusterhud.a $(LDLIBS)

# the demo apps draw with the helper library (C++ inside it: the C++ driver links)
$(OUT)/demo_nav $(OUT)/demo_gauge: $(DRAW_LIB)
$(OUT)/demo_nav $(OUT)/demo_gauge: TOOL_EXTRA := $(DRAW_LIB)
$(OUT)/demo_nav $(OUT)/demo_gauge: TOOL_LD    := $(if $(DRAW_CPP),$(CXX),$(CC))

# render_preview looks at what the helper makes and what the service's fitting does to it: helper library + fit.c
$(OUT)/render_preview: $(DRAW_LIB) $(OBJ)/src/render/fit.o
$(OUT)/render_preview: ALL_CFLAGS += -DCHS_PREVIEW_FULL -Isrc/render -Isrc/draw
$(OUT)/render_preview: TOOL_EXTRA := $(OBJ)/src/render/fit.o $(DRAW_LIB)
$(OUT)/render_preview: TOOL_LD    := $(if $(DRAW_CPP),$(CXX),$(CC))

# most_trace draws through the helper and fits with the service's fitting
$(OUT)/most_trace: $(DRAW_LIB) $(OBJ)/src/render/fit.o
$(OUT)/most_trace: ALL_CFLAGS += -Isrc/render -Isrc/draw
$(OUT)/most_trace: TOOL_EXTRA := $(OBJ)/src/render/fit.o $(DRAW_LIB)
$(OUT)/most_trace: TOOL_LD    := $(if $(DRAW_CPP),$(CXX),$(CC))

$(OBJ)/%.o: %.c $(CFG_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -MMD -MP -c -o $@ $<

$(OBJ)/%.o: %.cpp $(CFG_STAMP)
	@mkdir -p $(dir $@)
	$(CXX) $(ALL_CXXFLAGS) -MMD -MP -c -o $@ $<

test: all
	sh tests/run.sh

clean:
	rm -rf $(OUT)

-include $(shell find $(OBJ) -name '*.d' 2>/dev/null)
