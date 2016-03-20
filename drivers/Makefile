targets := $(subst .,,$(notdir $(shell find . -type d -name Console)))
targets_dir := $(addprefix $(store_drivers)/,$(targets))
acpi_source := $(shell find Acpi -name "*.c*")
acpi_objects := $(patsubst %.cpp,%.o,$(acpi_source))
acpi_objects := $(patsubst %.c,%.o,$(acpi_objects))
headers := $(shell find ../kernel-include -name "*")
depends := $(headers) Makefile ../Makefile


define make_target
$(store_drivers)/$(target): ../kernel-lib/crtiS.o ../kernel-lib/crtbeginS.o $(target)/$(target).o ../kernel-lib/crtendS.o
	@$(LD) -L../kernel-lib -lKernel --hash-style=gnu -z max-page-size=0x1000 --eh-frame-hdr -shared $$^ -o $$@
	@$(OBJCOPY) --only-keep-debug $(store_drivers)/$(target) ../symbols/$(target).dbg
	@$(OBJCOPY) --strip-debug --strip-unneeded $(store_drivers)/$(target)
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/$(target).dbg $(store_drivers)/$(target)

endef

.PHONY: build

build: $(targets_dir) #$(store_drivers)/Acpi

$(eval $(foreach target,$(targets),$(make_target)))

#$(store_drivers)/Acpi: ../kernel/crt/crti.o ../kernel/crt/crtbegin.o $(acpi_objects) ../kernel/crt/crtend.o
#	@$(LD) -z max-page-size=0x1000 --eh-frame-hdr -shared -L../kernel -lKernel $^ -o $@
#	@$(OBJCOPY) --only-keep-debug $@ ../symbols/Acpi.dbg
#	@$(OBJCOPY) --strip-debug $@
#	@$(OBJCOPY) --add-gnu-debuglink=../symbols/Acpi.dbg $@

%.o: %.cpp $(depends)
	@$(CPP) $(kernel_include) -Iacpi/include -fPIC -c $< -o $@

%.o: %.c $(depends)
	@$(CC) $(kernel_include) -Iacpi/include -fPIC -c $< -o $@