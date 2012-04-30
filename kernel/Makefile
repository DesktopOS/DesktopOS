asm_source := $(shell find . -name "*.asm")
c_source := $(shell find . -name "*.c" -not -path "*crt*")
cpp_source := $(shell find . -name "*.cpp")
cpp_source := $(cpp_source) $(shell find . -name "*.cc")
all_source := $(asm_source) $(c_source) $(cpp_source)
headers := $(shell find ../kernel-include -name "*") $(shell find include -name "*")
objects := $(patsubst %.cpp,%.o,$(all_source))
objects := $(patsubst %.cc,%.o,$(objects))
objects := $(patsubst %.c,%.o,$(objects))
objects := $(patsubst %.asm,%.o,$(objects))
depends := $(headers) Makefile ../Makefile link.ld
eh_depends := $(shell find libgcc_eh -name "*.h") Makefile ../Makefile link.ld


.PHONY: floppy clean

floppy: $(store_system)/Kernel libKernel.so

$(store_system)/Kernel: $(objects)
	$(LINK) -Tlink.ld /usr/lib32/crti.o $(libgcc_path)/crtbegin.o $^ $(libgcc_path)/crtend.o /usr/lib32/crtn.o -o $@
	@$(OBJCOPY) --only-keep-debug $@ ../symbols/Kernel.dbg
	@$(OBJCOPY) --strip-debug $@
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/Kernel.dbg $@

libKernel.so: $(objects)
	@$(LINK) -shared -Tlink.ld /usr/lib32/crti.o $(libgcc_path)/crtbegin.o $^ $(libgcc_path)/crtend.o /usr/lib32/crtn.o -o $@

crt/crti.o: crt/crti.S
	gcc -m32 -ffreestanding -c $< -o $@
	
crt/crtn.o: crt/crtn.S
	gcc -m32 -ffreestanding -c $< -o $@

%.o: %.asm Makefile ../Makefile
	$(ASM) $< -o $@

libgcc_eh/%.o: libgcc_eh/%.c $(eh_depends)
	$(GCC) -Ilibgcc_eh -c $< -o $@

%.o: %.c $(depends)
	$(CC) -Iinclude $(kernel_include) -c $< -o $@

%.o: %.cc $(depends)
	$(CPP) -Iinclude $(kernel_include) -c $< -o $@

%.o: %.cpp $(depends)
	$(CPP) -Iinclude $(kernel_include) -c $< -o $@

%.o: *.S $(depends)
	gcc -m32 -ffreestanding -c $< -o $@