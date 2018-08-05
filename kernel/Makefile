asm_source := $(shell find . -name "*.asm")
c_source := $(shell find . -name "*.c" -not -path "./crt/*")
cpp_source := $(shell find . -name "*.cpp" -not -path "./crt/*")
s_source := $(shell find . -name "*.s")
S_source := $(shell find . -name "*.S")
all_source := $(asm_source) $(c_source) $(cpp_source) $(s_source) $(S_source)
headers := $(shell find ../common-include/muon -name "*") $(shell find ../kernel-include -name "*") $(shell find include -name "*" -not -name asmoffsets.h)
objects := $(patsubst %.cpp,%.o,$(all_source))
objects := $(patsubst %.c,%.o,$(objects))
objects := $(patsubst %.asm,%.o,$(objects))
objects := $(patsubst %.s,%.o,$(objects))
objects := $(patsubst %.S,%.o,$(objects))
all_objects := crt/crti.o crt/crtbegin.o $(objects) crt/crtend.o
depends := $(headers) Makefile ../Makefile link.ld


.PHONY: build clean

build: ../kernel-lib/crtiS.o ../kernel-lib/crtbeginS.o ../kernel-lib/crtendS.o ../kernel-lib/libKernel.so $(store_system)/Kernel

$(store_system)/Kernel: $(all_objects)
	@$(LD) -L../kernel-lib -lKernel --hash-style=gnu -E -z max-page-size=0x1000 -Tlink.ld --eh-frame-hdr $^ -o $@
	@$(OBJCOPY) --only-keep-debug $@ ../symbols/Kernel.dbg
	@$(OBJCOPY) --strip-debug --strip-unneeded --add-gnu-debuglink=../symbols/Kernel.dbg $@

%.o: %.cpp $(depends)
	@$(CPP) $(kernel_flags) -I. -Iinclude $(kernel_include) -c $< -o $@

%.o: %.s $(depends)
	@$(As) $< -o $@

%.o: %.S include/internal/asmoffsets.h $(depends)
	@$(AS) $(kernel_flags) -Iunwind -Iinclude $< -o $@

%.o: %.asm $(depends)
	@$(ASM) $< -o $@

include/internal/asmoffsets.h: crt/asmoffsets.cpp $(depends)
	@$(CPP) -no-integrated-as -I. -Iinclude $(kernel_include) -S $< -o - | awk '$$1 == "->" { print "#define " $$2 " " substr($$3, 2) }' > $@

../kernel-lib/libKernel.so: crt/empty.c
	@$(CC) -fPIC -c $< -o crt/empty.o
	@$(LD) -shared crt/empty.o -o $@

../kernel-lib/%S.o: crt/%.c Makefile ../Makefile
	@$(CC) -fPIC -c $< -o $@

crt/%.o: crt/%.c Makefile ../Makefile
	@$(CC) $(kernel_flags) -c $< -o $@

stdc/%.o: stdc/%.c $(depends)
	@$(CC) $(kernel_flags) -w -Istdc/internal $(kernel_include) -c $< -o $@

%.o: %.c $(depends)
	@$(CC) $(kernel_flags) -Iinclude $(kernel_include) -c $< -o $@