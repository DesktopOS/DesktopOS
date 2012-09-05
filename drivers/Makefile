all_source := $(shell find . -name "*.cpp")
objects := $(patsubst %.cpp,%.o,$(all_source))
targets := $(subst .,,$(notdir $(shell find . -type d -name Console -or -name DiskDrive -or -name Ide)))
targets_dir := $(addprefix $(store_drivers)/,$(targets))
headers := $(shell find ../kernel-include -name "*")
depends := $(headers) Makefile ../Makefile


define make_target
$(store_drivers)/$(target): $(target)/$(target).o ../kernel/libgcc_eh/crtiS.o ../kernel/libgcc_eh/crtbeginS.o ../kernel/libgcc_eh/crtendS.o
	$(LD) -L../kernel -lKernel -melf_i386 -shared ../kernel/libgcc_eh/crtiS.o ../kernel/libgcc_eh/crtbeginS.o $(target)/$(target).o ../kernel/libgcc_eh/crtendS.o -o $(store_drivers)/$(target)
	@$(OBJCOPY) --only-keep-debug $(store_drivers)/$(target) ../symbols/$(target).dbg
	@$(OBJCOPY) --strip-debug $(store_drivers)/$(target)
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/$(target).dbg $(store_drivers)/$(target)


endef

.PHONY: all clean

all: $(targets_dir)

$(eval $(foreach target,$(targets),$(make_target)))

%.o: %.cpp $(depends)
	@$(CPP) $(kernel_include) -fPIC -c $< -o $@