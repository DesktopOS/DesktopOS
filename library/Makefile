desktop_source := $(shell find desktop -name "*.cpp")
desktop_source := $(desktop_source) $(shell find /usr/src/gcc-*/libstdc++-v3/libsupc++ -name "*.cc")
stdc_source := $(shell find stdc -name "*.c*")
graphics_source := $(shell find graphics -name "*.cpp")
all_source := $(desktop_source) $(stdc_source) $(graphics_source)
objects := $(patsubst %.cpp,%.o,$(all_source))
desktop_objects := $(patsubst %.cpp,%.o,$(desktop_source))
desktop_objects := $(patsubst %.cc,%.o,$(desktop_objects))
stdc_objects := $(patsubst %.cpp,%.o,$(stdc_source))
stdc_objects := $(patsubst %.c,%.o,$(stdc_objects))
graphics_objects := $(patsubst %.cpp,%.o,$(graphics_source))
cc_flags := -Istdc -shared -fPIC
link_flags := -L. -shared ../library/crt/crti.o /usr/src/build-gcc/gcc/crtbeginS.o
link_end := /usr/src/build-gcc/gcc/crtendS.o ../library/crt/crtn.o
headers := $(shell find ../user-include -name "*")
headers := $(headers) $(shell find stdc -name "*.h")
depends := $(headers) Makefile ../Makefile


.PHONY: all

all: crt/crti.o crt/crtn.o crt/crt0.o libDesktop.so libStandardC.so libGraphics.so

libDesktop.so: $(desktop_objects)
	$(LINK) $(link_flags) $^ /usr/cross/lib/gcc/i586-elf/4.6.2/libgcc.a /usr/cross/i586-elf/lib/libiberty.a $(link_end) -o $@
	$(OBJCOPY) --only-keep-debug $@ ../symbols/Desktop.dbg
	$(OBJCOPY) --strip-debug $@
	$(OBJCOPY) --add-gnu-debuglink=../symbols/Desktop.dbg $@ 
	cp $@ $(store_library)/Desktop

libStandardC.so: $(stdc_objects) libDesktop.so
	$(LINK) $(link_flags) -lDesktop $^ /usr/cross/lib/gcc/i586-elf/4.6.2/libgcc.a $(link_end) -o $@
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

%.o: %.cc $(depends)
	/usr/src/build-gcc/./gcc/xgcc -shared -shared-libgcc -I/usr/src/gcc-4.6.2/libstdc++-v3/libsupc++ -B/usr/src/build-gcc/./gcc -nostdinc++ -L/usr/src/build-gcc/i586-elf/libstdc++-v3/src -L/usr/src/build-gcc/i586-elf/libstdc++-v3/src/.libs -B/usr/cross/i586-elf/bin/ -B/usr/cross/i586-elf/lib/ -isystem /usr/cross/i586-elf/include -isystem /usr/cross/i586-elf/sys-include -I/usr/src/gcc-4.6.2/libstdc++-v3/../gcc -I/usr/src/build-gcc/i586-elf/libstdc++-v3/include/i586-elf -I/usr/src/build-gcc/i586-elf/libstdc++-v3/include -I/usr/src/gcc-4.6.2/libstdc++-v3/libsupc++ -fno-implicit-templates -Wall -Wextra -Wwrite-strings -Wcast-qual -fdiagnostics-show-location=once -ffunction-sections -fdata-sections -g -O2 -fPIC -DPIC -c $< -o $@
	
%.o: %.c $(depends)
	$(CC) $(user_include) $(cc_flags) $(optimizations) -c $< -o $@