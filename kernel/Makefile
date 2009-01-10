asm_source := $(shell find . -name "*.asm")
c_source := $(shell find . -name "*.c" -not -path "*stl*")
cpp_source := $(shell find . -name "*.cpp" -not -path "*stl*")
all_source := $(asm_source) $(c_source) $(cpp_source)
headers := $(shell find ../kernel-include -name "*")
objects := $(patsubst %.cpp,%.o,$(all_source))
objects := $(patsubst %.c,%.o,$(objects))
objects := $(patsubst %.asm,%.o,$(objects))
depends := $(headers) Makefile ../Makefile


.PHONY: floppy clean

floppy: $(store_system)/Kernel libKernel.so

$(store_system)/Kernel: $(objects) link.ld
	$(LINK) -Tlink.ld $^ /usr/cross/i586-elf/lib/libsupc++.a /usr/cross/lib/gcc/i586-elf/4.3.2/libgcc.a -o $@

libKernel.so: $(objects) link.ld
	$(LINK) -shared $^ /usr/cross/i586-elf/lib/libsupc++.a /usr/cross/lib/gcc/i586-elf/4.3.2/libgcc.a -o $@

%.o: %.asm Makefile ../Makefile
	$(ASM) $< -o $@

%.o: %.c $(depends)
	$(CC) $(kernel_include) -O1 -c $< -o $@

%.o: %.cpp $(depends)
	$(CPP) $(kernel_include) -O1 -c $< -o $@
