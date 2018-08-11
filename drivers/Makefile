targets := $(subst .,,$(notdir $(shell find . -type d -name Console -or -name Pci -or -name Vga)))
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

build: $(targets_dir) $(store_drivers)/Acpi

$(eval $(foreach target,$(targets),$(make_target)))

$(store_drivers)/Acpi: ../kernel-lib/crtiS.o ../kernel-lib/crtbeginS.o $(acpi_objects) ../kernel-lib/crtendS.o
	@$(LD) -L../kernel-lib -lKernel --hash-style=gnu -z max-page-size=0x1000 --eh-frame-hdr -shared $^ -o $@
	@$(OBJCOPY) --only-keep-debug $@ ../symbols/Acpi.dbg
	@$(OBJCOPY) --strip-debug --strip-unneeded $@
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/Acpi.dbg $@

%.o: %.cpp $(depends)
	@$(CPP) $(kernel_include) -I../common-include/acpi -fPIC -c $< -o $@

%.o: %.c $(depends)
	@$(CC) $(kernel_include) -I../common-include/acpi -fPIC -c $< -o $@