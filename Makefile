# Repeater plugin for urfd (Motorola IPSC, later Hytera IP Multi-Site), an urfd plugin (see reflector/Plugin.h)
#
# Built against the urfd source tree it runs with, with its build options:
#   make URFD=/path/to/urfd-ng/reflector
# urfd.ini then loads it:
#   [Plugins]
#   Load = /usr/local/lib/urfd/ipsc.so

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
CFLAGS += -DRPT_NS=rpt_ipsc -I$(URFD) -I.

PLUGIN = ipsc.so
SRCS = $(wildcard core/*.cpp ipsc/*.cpp)
OBJS = $(SRCS:.cpp=.o)
DEPS = $(SRCS:.cpp=.d)

all : $(PLUGIN)

# the symbols of urfd stay open, the urfd executable has them (-rdynamic)
$(PLUGIN) : $(OBJS)
	$(CXX) -shared $^ -o $@

%.o : %.cpp
	$(CXX) $(CFLAGS) -c $< -o $@

clean :
	$(RM) core/*.o core/*.d ipsc/*.o ipsc/*.d $(PLUGIN) tests/check

-include $(DEPS)

install : $(PLUGIN)
	mkdir -p $(PLUGINDIR)
	cp -f $(PLUGIN) $(PLUGINDIR)/

uninstall :
	$(RM) $(PLUGINDIR)/$(PLUGIN)

# host tests of the protocol code without urfd: every source that does not need urfd's headers
CHECK_CFLAGS ?= $(shell pkg-config --cflags libcrypto 2>/dev/null)
CHECK_LIBS ?= $(shell pkg-config --libs libcrypto 2>/dev/null || echo -lcrypto)

CHECK_SRCS = $(filter-out core/RepeaterClient.cpp core/RepeaterDmr.cpp core/RepeaterIni.cpp ipsc/IpscProtocol.cpp ipsc/IpscPlugin.cpp hytera/HyteraProtocol.cpp hytera/HyteraPlugin.cpp,$(wildcard core/*.cpp ipsc/*.cpp hytera/*.cpp))
CHECK_TESTS = tests/check.cpp $(wildcard tests/t_*.cpp)
CHECK_HDRS = $(wildcard core/*.h ipsc/*.h hytera/*.h tests/*.h)

check : tests/check
	./tests/check

tests/check : $(CHECK_SRCS) $(CHECK_TESTS) $(CHECK_HDRS)
	$(CXX) -O1 -W -Wall -Werror -std=c++17 -DRPT_NS=rpt_test -I. $(CHECK_CFLAGS) $(CHECK_SRCS) $(CHECK_TESTS) $(CHECK_LIBS) -o $@

.PHONY : all clean install uninstall check
