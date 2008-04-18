desktop_source := $(shell find desktop -name "*.cpp")
stdc_source := $(shell find stdc -name "*.c*" -not -path "*.svn*")
posix_source := $(shell find posix -name "*.cpp")
graphics_source := $(shell find graphics -name "*.cpp")
all_source := $(desktop_source) $(stdc_source) $(posix_source) $(graphics_source)
objects := $(patsubst %.cpp,%.o,$(all_source))
desktop_objects := $(patsubst %.cpp,%.o,$(desktop_source))
stdc_objects := $(patsubst %.cpp,%.o,$(stdc_source))
stdc_objects := $(patsubst %.c,%.o,$(stdc_objects))
posix_objects := $(patsubst %.cpp,%.o,$(posix_source))
graphics_objects := $(patsubst %.cpp,%.o,$(graphics_source))
cc_flags := -Iinclude -Istdc -shared -fPIC
link_flags := -L. -shared
headers := $(shell find include -name "*" -not -path "*.svn*")
headers := $(headers) $(shell find stdc -name "*.h" -not -path "*.svn*")
depends := $(headers) Makefile ../Makefile


.PHONY: all

all: start.o libDesktop.so libStandardC.so libPOSIX.so libGraphics.so

libDesktop.so: $(desktop_objects)
	$(LINK) $(link_flags) $^ -o $@
	cp $@ $(store_library)/Desktop
	cp $@ $(disk_library)/Desktop

libStandardC.so: $(stdc_objects) libDesktop.so
	$(LINK) $(link_flags) -lDesktop $^ /usr/cross/libgcc/_divdi3.o /usr/cross/libgcc/_moddi3.o /usr/cross/libgcc/_udivdi3.o /usr/cross/libgcc/_umoddi3.o -o $@
	cp $@ dbgStandardC.so
	i586-elf-strip $@
	cp $@ $(store_library)/StandardC
	cp $@ $(disk_library)/StandardC

libPOSIX.so: $(posix_objects) libDesktop.so libStandardC.so
	$(LINK) $(link_flags) -lDesktop -lStandardC $^ -o $@
	cp $@ $(store_library)/POSIX
	cp $@ $(disk_library)/POSIX

libGraphics.so: $(graphics_objects) libDesktop.so libStandardC.so
	$(LINK) $(link_flags) -lDesktop -lStandardC $^ -o $@
	cp $@ $(store_library)/Graphics
	cp $@ $(disk_library)/Graphics

start.o: start.cpp
	$(CC) $(standard_cpp) -Iinclude -c $< -o $@

%.o: %.cpp $(depends)
	$(CC) $(standard_cpp) $(cc_flags) $(optimizations) -c $< -o $@
	
%.o: %.c $(depends)
	$(CC) $(standard_c) $(cc_flags) $(optimizations) -c $< -o $@
