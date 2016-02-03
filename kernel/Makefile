asm_source := $(shell find . -name "*.asm")
c_source := $(shell find . -name "*.c" -not -name "crt*")
cpp_source := boot/main.cpp debug/serial.cpp kernel/descriptor.cpp kernel/DisabledInterruptsRegion.cpp kernel/panic.cpp kernel/stack.cpp memory/address.cpp memory/loader.cpp memory/paging.cpp memory/physical.cpp $(shell find libcxx -name "*.cpp") $(shell find libcxxabi -name "*.cpp") $(shell find unwind -name "*.cpp")
s_source := $(shell find . -name "*.s")
all_source := $(asm_source) $(c_source) $(cpp_source) $(s_source)
headers := $(shell find ../kernel-include -name "*") $(shell find include -name "*")
objects := $(patsubst %.cpp,%.o,$(all_source))
objects := $(patsubst %.c,%.o,$(objects))
objects := $(patsubst %.asm,%.o,$(objects))
objects := $(patsubst %.s,%.o,$(objects))
all_objects := crt/crti.o crt/crtbegin.o $(objects) crt/crtend.o
depends := $(headers) Makefile ../Makefile link.ld


.PHONY: build clean

build: $(store_system)/Kernel

$(store_system)/Kernel: $(all_objects) crt/crti.o crt/crtbegin.o crt/crtend.o
	@$(LD) -z max-page-size=0x1000 -Tlink.ld $^ -o $@
	@$(OBJCOPY) --only-keep-debug $@ ../symbols/Kernel.dbg
	@$(OBJCOPY) --strip-unneeded --discard-all --keep-symbols=exports.def $@
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/Kernel.dbg $@

#libKernel.so: $(all_objects) crt/crti.o crt/crtbegin.o crt/crtend.o exports.def
#	@$(LD) -z max-page-size=0x1000 -Tlink.ld $^ -o $@
#	$(OBJCOPY) --strip-unneeded --discard-all --keep-symbols=exports.def $@

%.o: %.asm $(depends)
	@$(ASM) $< -o $@

%.o: %.cpp $(depends)
	@$(CPP) -I. -Iinclude -Iamd64 $(kernel_include) -c $< -o $@

%.o: %.s $(depends)
	@$(AS) $< -o $@

stdc/%.o: stdc/%.c $(depends)
	@$(CC) -w -Istdc/internal $(kernel_include) -c $< -o $@

%.o: %.c $(depends)
	@$(CC) -Iinclude $(kernel_include) -c $< -o $@