#
# Makefile
#
# Targets:
# 	all
#       The default target, if no target is specified. Compiles source files
#       as necessary and links them into the final executable.
#   bear
#	   Generates a compile_commands.json file for use with LSPs.
#   clean
#       Removes all object files and executables.
#   install
#	   Installs chewie and scripts into the directory specified by the prefix
#	   variable. Defaults to /usr/local.
#	uninstall
#	   Removes chewie from bin, all the scripts from sbin and ~/.cache/chewie
# Variables:
#   CC
#	   The C compiler to use. Defaults to gcc.
#   CFLAGS
#	   Flags to pass to the C compiler. Defaults to -I/usr/include. If libcurl
#	   or libjson-c are installed in a non-standard location, you may need to
#	   add -I/path/to/include to this variable. Homebrew and MacPorts
#	   (/opt/local) include paths are added automatically when found.
#   debug=1
#       Build chewie with debug info
#   LDFLAGS
#	   Flags to pass to the linker. Defaults to -L/usr/lib. If libcurl or
#	   libjson-c are installed in a non-standard location, you may need to add
#	   -L/path/to/lib to this variable. Homebrew and MacPorts library paths
#	   are added automatically when found.
#   prefix
#	   The directory to install chewie into. Defaults to /usr/local. chewie is
#	   installed into $(prefix)/bin and chewie-chat and qcg are installed into
#      $(prefix)/sbin.
#

ifeq ($(CC),)
CC = gcc
endif
# "override" so these are still applied when CFLAGS/LDFLAGS are given on the
# make command line (otherwise e.g. debug=1 would silently lose -DDEBUG).
override CFLAGS += -Wall -Wextra -I/usr/include
override LDFLAGS += -L/usr/lib
BREW_PREFIX := $(shell brew --prefix 2>/dev/null)
ifneq ($(BREW_PREFIX),)
override CFLAGS += -I$(BREW_PREFIX)/include
override LDFLAGS += -L$(BREW_PREFIX)/lib
endif
ifneq ($(wildcard /opt/local/include/json-c),)
override CFLAGS += -I/opt/local/include
override LDFLAGS += -L/opt/local/lib
endif
ifdef debug
override CFLAGS += -g3 -D DEBUG
else
override CFLAGS += -O3 -flto
override LDFLAGS += -flto
endif
ifeq ($(prefix),)
prefix = /usr/local
endif

LIBS = -lcurl -ljson-c

OBJS = main.o action.o agent.o anthropic.o api.o config.o configure.o context.o copt.o debug.o file.o function.o google.o input.o log.o mcp.o ollama.o openai.o output.o sse.o

.PHONY: all bear clean install uninstall

all: chewie

bear:
	make clean
	bear -- make

clean:
	- rm -f chewie
	- rm -f *.o

action.o : chewie.h debug.h log.h action.h agent.h api.h configure.h context.h file.h function.h input.h mcp.h setting.h
agent.o : chewie.h debug.h log.h agent.h config.h configure.h file.h function.h setting.h
anthropic.o : chewie.h debug.h log.h action.h anthropic.h api.h context.h file.h function.h output.h setting.h sse.h
api.o : chewie.h debug.h log.h anthropic.h api.h google.h ollama.h openai.h setting.h
config.o : chewie.h debug.h log.h api.h config.h file.h function.h mcp.h
configure.o : chewie.h debug.h log.h action.h agent.h api.h config.h configure.h context.h copt.h file.h function.h mcp.h setting.h
context.o : chewie.h debug.h log.h context.h file.h
copt.o : copt.h
debug.o : debug.h
file.o : chewie.h debug.h log.h file.h
function.o : chewie.h debug.h log.h agent.h file.h function.h mcp.h setting.h
google.o : chewie.h debug.h log.h action.h api.h config.h context.h file.h function.h google.h output.h setting.h sse.h
input.o : chewie.h debug.h log.h file.h input.h
log.o : log.h
mcp.o : chewie.h debug.h log.h file.h mcp.h setting.h
main.o : chewie.h debug.h log.h action.h api.h configure.h context.h file.h input.h ollama.h openai.h setting.h
ollama.o : chewie.h debug.h log.h api.h context.h file.h ollama.h setting.h
openai.o : chewie.h debug.h log.h api.h config.h context.h file.h openai.h output.h setting.h sse.h
output.o : chewie.h debug.h log.h file.h output.h setting.h
sse.o : chewie.h debug.h log.h output.h sse.h

chewie : $(OBJS)
	$(CC) $(LDFLAGS) $^ $(LIBS) -o $@
ifndef debug
	strip $@
endif

%.o : %.c
	$(CC) $(CFLAGS) -c $< -o $@

install: chewie chewie-chat eliza qb qc qg qn
	mkdir -p ~/.cache/chewie
	install -m 755 chewie $(prefix)/bin
	install -m 755 chewie-chat $(prefix)/sbin 
	install -m 755 eliza $(prefix)/sbin
	install -m 755 qb $(prefix)/sbin
	install -m 755 qc $(prefix)/sbin
	install -m 755 qg $(prefix)/sbin
	install -m 755 qn $(prefix)/sbin

uninstall:
	- rm -rf ~/.cache/chewie
	- rm -f $(prefix)/bin/chewie
	- rm -f $(prefix)/sbin/chewie-chat
	- rm -f $(prefix)/sbin/eliza
	- rm -f $(prefix)/sbin/qb
	- rm -f $(prefix)/sbin/qc
	- rm -f $(prefix)/sbin/qg
	- rm -f $(prefix)/sbin/qn

