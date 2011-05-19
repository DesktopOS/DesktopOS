asm_source := $(shell find . -name "*.asm")
c_source := $(shell find . -name "*.c" -not -path "*stl*" -not -path "*crt*")
cpp_source := $(shell find . -name "*.cpp" -not -path "*stl*")
all_source := $(asm_source) $(c_source) $(cpp_source)
headers := $(shell find ../kernel-include -name "*") $(shell find include -name "*")
objects := $(patsubst %.cpp,%.o,$(all_source))
objects := $(patsubst %.c,%.o,$(objects))
objects := $(patsubst %.asm,%.o,$(objects))
depends := $(headers) Makefile ../Makefile link.ld


.PHONY: floppy clean

floppy: crt/crtn.o $(store_system)/Kernel libKernel.so

$(store_system)/Kernel: crt/crti.o /usr/src/build-gcc/i586-elf/libgcc/crtbegin.o $(objects)
	$(LINK) -Tlink.ld $^ /usr/cross/i586-elf/lib/libsupc++.a /usr/cross/lib/gcc/i586-elf/4.5.2/libgcc.a /usr/src/build-gcc/i586-elf/libgcc/crtend.o crt/crtn.o -o $@
	$(OBJCOPY) --only-keep-debug $@ ../symbols/Kernel.dbg
	$(OBJCOPY) --strip-debug $@
	$(OBJCOPY) --add-gnu-debuglink=../symbols/Kernel.dbg $@ 

libKernel.so: crt/crti.o /usr/src/build-gcc/i586-elf/libgcc/crtbegin.o $(objects)
	$(LINK) -Tlink.ld -shared $^ /usr/cross/i586-elf/lib/libsupc++.a /usr/cross/lib/gcc/i586-elf/4.5.2/libgcc.a /usr/src/build-gcc/i586-elf/libgcc/crtend.o crt/crtn.o -o $@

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

%.o: %.asm Makefile ../Makefile
	$(ASM) $< -o $@

%.o: %.c $(depends)
	$(CC) $(kernel_include) -Iinclude -O1 -c $< -o $@

%.o: %.cpp $(depends)
	$(CPP) $(kernel_include) -Iinclude -O1 -c $< -o $@
