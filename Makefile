# Repeater plugins for urfd (Motorola IPSC: ipsc.so, Hytera IP Multi-Site: hytera.so), urfd plugins
# (see reflector/Plugin.h)
#
# Built against the urfd source tree they run with, with its build options:
#   make URFD=/path/to/urfd-ng/reflector
# urfd.ini then loads one or both:
#   [Plugins]
#   Load = /usr/local/lib/urfd/ipsc.so
#   Load = /usr/local/lib/urfd/hytera.so

URFD ?= ../../reflector
PLUGINDIR ?= /usr/local/lib/urfd

# make check needs no urfd, only OpenSSL's libcrypto; clean and uninstall need none either
NOURFD_GOALS = check clean uninstall
ifneq ($(if $(MAKECMDGOALS),$(filter-out $(NOURFD_GOALS),$(MAKECMDGOALS)),all),)
ifeq ($(wildcard $(URFD)/urfd.mk),)
$(error $(URFD)/urfd.mk not found: set URFD= to urfd-ng's reflector/, where reflector/build.sh copies it from config/urfd.mk)
endif
include $(URFD)/urfd.mk
endif

# what changes class layouts must be as in urfd's Makefile, urfd checks it
ifeq ($(debug), true)
CFLAGS = -ggdb3 -DDEBUG -W -Werror -std=c++17 -fPIC -MMD -MD
else
CFLAGS = -O2 -W -Werror -std=c++17 -fPIC -MMD -MD
endif
ifneq ($(DHT), true)
CFLAGS += -DNO_DHT
endif
CFLAGS += -I$(URFD) -I.

# each plugin from the shared core and its vendor code, in a namespace of its own (core/Ns.h),
# so that two plugins loaded into one urfd never share a symbol
PLUGINS = ipsc.so hytera.so
IPSC_SRCS = $(wildcard core/*.cpp ipsc/*.cpp)
HYTERA_SRCS = $(wildcard core/*.cpp hytera/*.cpp)
IPSC_OBJS = $(IPSC_SRCS:%.cpp=build/ipsc/%.o)
HYTERA_OBJS = $(HYTERA_SRCS:%.cpp=build/hytera/%.o)
DEPS = $(IPSC_OBJS:.o=.d) $(HYTERA_OBJS:.o=.d)

all : $(PLUGINS)

# the symbols of urfd stay open, the urfd executable has them (-rdynamic)
ipsc.so : $(IPSC_OBJS)
	$(CXX) -shared $^ -o $@

hytera.so : $(HYTERA_OBJS)
	$(CXX) -shared $^ -o $@

build/ipsc/%.o : %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CFLAGS) -DRPT_NS=rpt_ipsc -c $< -o $@

build/hytera/%.o : %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CFLAGS) -DRPT_NS=rpt_hytera -c $< -o $@

clean :
	$(RM) -r build
	$(RM) $(PLUGINS) tests/check

-include $(DEPS)

install : $(PLUGINS)
	mkdir -p $(PLUGINDIR)
	cp -f $(PLUGINS) $(PLUGINDIR)/

uninstall :
	$(RM) $(addprefix $(PLUGINDIR)/,$(PLUGINS))

# host tests of the protocol code without urfd: every source that does not need urfd's headers
CHECK_CFLAGS ?= $(shell pkg-config --cflags libcrypto 2>/dev/null)
CHECK_LIBS ?= $(shell pkg-config --libs libcrypto 2>/dev/null || echo -lcrypto)

CHECK_SRCS = $(filter-out core/RepeaterClient.cpp core/RepeaterDmr.cpp core/RepeaterHost.cpp core/RepeaterIni.cpp ipsc/IpscProtocol.cpp ipsc/IpscPlugin.cpp hytera/HyteraProtocol.cpp hytera/HyteraPlugin.cpp,$(wildcard core/*.cpp ipsc/*.cpp hytera/*.cpp))
CHECK_TESTS = tests/check.cpp $(wildcard tests/t_*.cpp)
CHECK_HDRS = $(wildcard core/*.h ipsc/*.h hytera/*.h tests/*.h)

check : tests/check
	./tests/check

tests/check : $(CHECK_SRCS) $(CHECK_TESTS) $(CHECK_HDRS)
	$(CXX) -O1 -W -Wall -Werror -std=c++17 -DRPT_NS=rpt_test -I. $(CHECK_CFLAGS) $(CHECK_SRCS) $(CHECK_TESTS) $(CHECK_LIBS) -o $@

.PHONY : all clean install uninstall check
