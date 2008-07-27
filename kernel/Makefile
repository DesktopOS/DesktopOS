asm_source := $(shell find . -name "*.asm")
c_source := $(shell find . -name "*.c" -not -path "*stl*")
cpp_source := $(shell find . -name "*.cpp" -not -path "*stl*")
all_source := $(asm_source) $(c_source) $(cpp_source)
headers := $(shell find ../kernel-include -name "*")
objects := $(patsubst %.cpp,%.o,$(all_source))
objects := $(patsubst %.c,%.o,$(objects))
objects := $(patsubst %.asm,%.o,$(objects))
include_dir := -I../kernel-include
depends := $(headers) Makefile ../Makefile


.PHONY: floppy clean

floppy: $(store_system)/Kernel libKernel.so

$(store_system)/Kernel: $(objects)
	$(LINK) -Tlink.ld $^ -o $@
	cp $@ $(disk_system)/Kernel

libKernel.so: $(objects)
	$(LINK) -shared $^ -o $@

%.o: %.asm Makefile ../Makefile
	$(ASM) $< -o $@

%.o: %.c $(depends)
	$(CC) $(standard_c) $(include_dir) -O1 -c $< -o $@

%.o: %.cpp $(depends)
	$(CC) $(standard_cpp) $(include_dir) -O1 -c $< -o $@
