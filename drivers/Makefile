all_source := $(shell find . -name "*.cpp")
cc_flags := -shared -fPIC
link_flags := -L../kernel -lKernel -shared ../kernel/crt/crti.o /usr/src/build-gcc/i586-elf/libgcc/crtbegin.o
link_end := /usr/src/build-gcc/i586-elf/libgcc/crtend.o ../kernel/crt/crtn.o
objects := $(patsubst %.cpp,%.o,$(all_source))
targets := $(subst .,,$(notdir $(shell find . -type d)))
targets_dir := $(addprefix $(store_drivers)/,$(targets))
headers := $(shell find ../kernel-include -name "*")
depends := $(headers) Makefile ../Makefile


define make_target
$(store_drivers)/$(target): $(target)/$(target).o
	$(LINK) $(link_flags) $(target)/$(target).o $(link_end) -o $(store_drivers)/$(target)
	$(OBJCOPY) --only-keep-debug $(store_drivers)/$(target) ../symbols/$(target).dbg
	$(OBJCOPY) --strip-debug $(store_drivers)/$(target)
	$(OBJCOPY) --add-gnu-debuglink=../symbols/$(target).dbg $(store_drivers)/$(target)


endef

.PHONY: all clean

all: $(targets_dir)

$(eval $(foreach target,$(targets),$(make_target)))

%.o: %.cpp $(depends)
	$(CPP) $(kernel_include) $(cc_flags) $(optimizations) -c $< -o $@
