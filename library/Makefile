desktop_source := $(shell find desktop -name "*.cpp")
stdc_source := $(shell find stdc -name "*.c*")
graphics_source := $(shell find graphics -name "*.cpp")
all_source := $(desktop_source) $(stdc_source) $(graphics_source)
objects := $(patsubst %.cpp,%.o,$(all_source))
desktop_objects := $(patsubst %.cpp,%.o,$(desktop_source))
stdc_objects := $(patsubst %.cpp,%.o,$(stdc_source))
stdc_objects := $(patsubst %.c,%.o,$(stdc_objects))
graphics_objects := $(patsubst %.cpp,%.o,$(graphics_source))
cc_flags := -Istdc -shared -fPIC
link_flags := -L. -shared ../library/crt/crti.o /usr/src/build-gcc/i586-elf/libgcc/crtbegin.o
link_end := /usr/src/build-gcc/i586-elf/libgcc/crtend.o ../library/crt/crtn.o
headers := $(shell find ../user-include -name "*")
headers := $(headers) $(shell find stdc -name "*.h")
depends := $(headers) Makefile ../Makefile


.PHONY: all

all: crt/crti.o crt/crtn.o crt/crt0.o libDesktop.so libStandardC.so libGraphics.so

libDesktop.so: $(desktop_objects)
	$(LINK) $(link_flags) $^ /usr/cross/i586-elf/lib/libsupc++.a /usr/cross/lib/gcc/i586-elf/4.3.2/libgcc.a $(link_end) -o $@
	$(OBJCOPY) --only-keep-debug $@ ../symbols/Desktop.dbg
	$(OBJCOPY) --strip-debug $@
	$(OBJCOPY) --add-gnu-debuglink=../symbols/Desktop.dbg $@ 
	cp $@ $(store_library)/Desktop

libStandardC.so: $(stdc_objects) libDesktop.so
	$(LINK) $(link_flags) -lDesktop $^ /usr/cross/i586-elf/lib/libsupc++.a /usr/cross/lib/gcc/i586-elf/4.3.2/libgcc.a $(link_end) -o $@
	$(OBJCOPY) --only-keep-debug $@ ../symbols/StandardC.dbg
	$(OBJCOPY) --strip-debug $@
	$(OBJCOPY) --add-gnu-debuglink=../symbols/StandardC.dbg $@ 
	cp $@ $(store_library)/StandardC

libGraphics.so: $(graphics_objects) libDesktop.so libStandardC.so
	$(LINK) $(link_flags) -lDesktop -lStandardC $^ $(link_end) -o $@
	$(OBJCOPY) --only-keep-debug $@ ../symbols/Graphics.dbg
	$(OBJCOPY) --strip-debug $@
	$(OBJCOPY) --add-gnu-debuglink=../symbols/Graphics.dbg $@ 
	cp $@ $(store_library)/Graphics
	
crt/initfini.s: crt/initfini.c $(depends)
	i586-elf-gcc -g0 -fPIC -fno-unit-at-a-time -fno-inline-functions -nostdlib -nostdinc -Wall -march=pentium-mmx -mtune=i686 $(kernel_include) -O1 -S $< -o $@

crt/defs.h: crt/initfini.s
	sed -n -e '/@TESTS_BEGIN/,/@TESTS_END/p' $< | awk -f crt/defs.awk > $@

crt/crti.S: crt/initfini.s crt/defs.h
	sed -n -e '1,/@HEADER_ENDS/p' -e '/@_.*_PROLOG_BEGINS/,/@_.*_PROLOG_ENDS/p' -e '/@TRAILER_BEGINS/,$$p' $< > $@
	
crt/crtn.S: crt/initfini.s crt/defs.h
	sed -n -e '1,/@HEADER_ENDS/p' -e '/@_.*_EPILOG_BEGINS/,/@_.*_EPILOG_ENDS/p' -e '/@TRAILER_BEGINS/,$$p' $< > $@

crt/crti.o: crt/crti.S
	i586-elf-gcc -ffreestanding -c $< -o $@
	
crt/crtn.o: crt/crtn.S
	i586-elf-gcc -ffreestanding -c $< -o $@

crt/crt0.o: crt/start.cpp
	$(CPP) $(user_include) -c $< -o $@

%.o: %.cpp $(depends)
	$(CPP) $(user_include) $(cc_flags) $(optimizations) -c $< -o $@
	
%.o: %.c $(depends)
	$(CC) $(user_include) $(cc_flags) $(optimizations) -c $< -o $@
