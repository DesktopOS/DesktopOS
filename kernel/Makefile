asm_source := $(shell find . -name "*.asm" -not -path "*amd64*")
c_source := $(shell find . -name "*.c" -not -name "crt*")
cpp_source := $(shell find . -name "*.cpp" -not -path "*amd64*")
all_source := $(asm_source) $(c_source) $(cpp_source)
headers := $(shell find ../kernel-include -name "*") $(shell find include -name "*") $(shell find libgcc_eh -name "*.h") $(shell find x86 -name "*.h")
objects := $(patsubst %.cpp,%.o,$(all_source))
objects := $(patsubst %.c,%.o,$(objects))
objects := $(patsubst %.asm,%.o,$(objects))
all_objects := libgcc_eh/crti.o libgcc_eh/crtbegin.o $(objects) libgcc_eh/crtend.o
depends := $(headers) Makefile ../Makefile x86/link.ld


.PHONY: build clean

build: $(store_system)/Kernel libKernel.so libgcc_eh/crtiS.o libgcc_eh/crtbeginS.o libgcc_eh/crtendS.o

$(store_system)/Kernel: $(all_objects)
	$(LD) -z max-page-size=0x1000 -Tx86/link.ld $^ -o $@
	@$(OBJCOPY) --only-keep-debug $@ ../symbols/Kernel.dbg
	@$(OBJCOPY) --strip-debug $@
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/Kernel.dbg $@

libKernel.so: $(all_objects)
	@$(LD) -z max-page-size=0x1000 -Tx86/link.ld -shared $^ -o $@

%.o: %.asm Makefile ../Makefile
	@$(ASM) $< -o $@

%.o: %.cpp $(depends)
	@$(CPP) -Iinclude -Ix86 $(kernel_include) -c $< -o $@

crt%S.o: crt%S.c $(depends)
	@$(CC) -Iinclude -Ix86 $(kernel_include) -fPIC -c $< -o $@

%.o: %.c $(depends)
	@$(CC) -Iinclude -Ix86 $(kernel_include) -c $< -o $@