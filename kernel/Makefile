asm_source := $(shell find . -name "*.asm")
c_source := $(shell find . -name "*.c" -not -name "crt*")
cpp_source := $(shell find . -name "*.cpp")
all_source := $(asm_source) $(c_source) $(cpp_source)
headers := $(shell find ../kernel-include -name "*") $(shell find include -name "*")
objects := $(patsubst %.cpp,%.o,$(all_source))
objects := $(patsubst %.c,%.o,$(objects))
objects := $(patsubst %.asm,%.o,$(objects))
all_objects := libgcc_eh/crtn.o libgcc_eh/crtbegin.o $(objects) libgcc_eh/crtend.o
depends := $(headers) Makefile ../Makefile link.ld


.PHONY: floppy clean

floppy: $(store_system)/Kernel libKernel.so

$(store_system)/Kernel: $(all_objects)
	$(LINK) -Tlink.ld $^ -o $@
	@$(OBJCOPY) --only-keep-debug $@ ../symbols/Kernel.dbg
	@$(OBJCOPY) --strip-debug $@
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/Kernel.dbg $@

libKernel.so: $(all_objects)
	@$(LINK) -shared -Tlink.ld $^ -o $@

%.o: %.asm Makefile ../Makefile
	$(ASM) $< -o $@

%.o: %.cpp $(depends)
	$(CPP) -Iinclude $(kernel_include) -c $< -o $@

%.o: %.c $(depends)
	$(CC) -Iinclude $(kernel_include) -c $< -o $@