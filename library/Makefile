desktop_source := $(shell find desktop -name "*.cpp")
stdc_source := $(shell find stdc -name "*.c*")
graphics_source := $(shell find graphics -name "*.cpp")
all_source := $(desktop_source) $(stdc_source) $(graphics_source)
objects := $(patsubst %.cpp,%.o,$(all_source))
desktop_objects := $(patsubst %.cpp,%.o,$(desktop_source))
stdc_objects := $(patsubst %.cpp,%.o,$(stdc_source))
stdc_objects := $(patsubst %.c,%.o,$(stdc_objects))
graphics_objects := $(patsubst %.cpp,%.o,$(graphics_source))
cc_flags := -Iinclude -Istdc -shared -fPIC
link_flags := -L. -shared
headers := $(shell find include -name "*")
headers := $(headers) $(shell find stdc -name "*.h")
depends := $(headers) Makefile ../Makefile


.PHONY: all

all: start.o libDesktop.so libStandardC.so libGraphics.so

libDesktop.so: $(desktop_objects)
	$(LINK) $(link_flags) $^ -o $@
	cp $@ $(store_library)/Desktop
	cp $@ $(disk_library)/Desktop

libStandardC.so: $(stdc_objects) libDesktop.so
	$(LINK) $(link_flags) -lDesktop $^ /usr/cross/libgcc/_divdi3.o /usr/cross/libgcc/_moddi3.o /usr/cross/libgcc/_udivdi3.o /usr/cross/libgcc/_umoddi3.o -o $@
	i586-elf-strip $@
	cp $@ $(store_library)/StandardC
	cp $@ $(disk_library)/StandardC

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
