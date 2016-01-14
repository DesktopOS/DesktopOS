asm_source := $(shell find . -name "*.asm" -not -path "*x86*")
c_source := $(shell find . -name "*.c" -not -name "crt*")
cpp_source := $(shell find . -name "*.cpp" -not -path "*x86*")
s_source := $(shell find . -name "*.s")
all_source := $(asm_source) $(c_source) $(cpp_source) $(s_source)
headers := $(shell find ../kernel-include -name "*") $(shell find include -name "*") $(shell find amd64 -name "*.h")
objects := $(patsubst %.cpp,%.o,$(all_source))
objects := $(patsubst %.c,%.o,$(objects))
objects := $(patsubst %.asm,%.o,$(objects))
objects := $(patsubst %.s,%.o,$(objects))
all_objects := crt/crti.o crt/crtbegin.o $(objects) crt/crtend.o
depends := $(headers) Makefile ../Makefile amd64/link.ld


.PHONY: build clean

build: $(store_system)/Kernel libKernel.so crt/crtiS.o crt/crtbeginS.o crt/crtendS.o

$(store_system)/Kernel: $(all_objects)
	$(LD) -z max-page-size=0x1000 -Tamd64/link.ld $^ -o $@
	@$(OBJCOPY) --only-keep-debug $@ ../symbols/Kernel.dbg
	@$(OBJCOPY) --strip-debug $@
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/Kernel.dbg $@

libKernel.so: $(all_objects)
	@$(LD) -z max-page-size=0x1000 -Tamd64/link.ld $^ -o $@

%.o: %.asm $(depends)
	@$(ASM) $< -o $@

%.o: %.cpp $(depends)
	@$(CPP) -I. -Iinclude -Iamd64 $(kernel_include) -c $< -o $@

%.o: %.s $(depends)
	@$(AS) $< -o $@

crt%S.o: crt%S.c $(depends)
	@$(CC) -I. -Iinclude -Iamd64 $(kernel_include) -c $< -o $@

%.o: %.c $(depends)
	@$(CC) -I. -Iinclude -Iamd64 -Istdc/internal $(kernel_include) -c $< -o $@