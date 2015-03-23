targets := $(subst .,,$(notdir $(shell find . -type d -name Console -or -name DiskDrive -or -name DiskPartition -or -name Fat -or -name Ide -or -name Pci -or -name Test)))
targets_dir := $(addprefix $(store_drivers)/,$(targets))
acpi_source := $(shell find Acpi -name "*.c*")
acpi_objects := $(patsubst %.cpp,%.o,$(acpi_source))
acpi_objects := $(patsubst %.c,%.o,$(acpi_objects))
headers := $(shell find ../kernel-include -name "*") $(shell find Acpi -name "*.h")
depends := $(headers) Makefile ../Makefile


define make_target
$(store_drivers)/$(target): ../kernel/libgcc_eh/crtiS.o ../kernel/libgcc_eh/crtbeginS.o $(target)/$(target).o ../kernel/libgcc_eh/crtendS.o
	$(LD) -L../kernel -lKernel -melf_i386 -shared ../kernel/libgcc_eh/crtiS.o ../kernel/libgcc_eh/crtbeginS.o $(target)/$(target).o ../kernel/libgcc_eh/crtendS.o -o $(store_drivers)/$(target)
	@$(OBJCOPY) --only-keep-debug $(store_drivers)/$(target) ../symbols/$(target).dbg
	@$(OBJCOPY) --strip-debug $(store_drivers)/$(target)
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/$(target).dbg $(store_drivers)/$(target)


endef

.PHONY: all clean

all: $(targets_dir) $(store_drivers)/Acpi

$(eval $(foreach target,$(targets),$(make_target)))

$(store_drivers)/Acpi: ../kernel/libgcc_eh/crtiS.o ../kernel/libgcc_eh/crtbeginS.o $(acpi_objects) ../kernel/libgcc_eh/crtendS.o
	$(LD) -L../kernel -lKernel -melf_i386 -shared $^ -o $@
	@$(OBJCOPY) --only-keep-debug $@ ../symbols/Acpi.dbg
	@$(OBJCOPY) --strip-debug $@
	@$(OBJCOPY) --add-gnu-debuglink=../symbols/Acpi.dbg $@

%.o: %.cpp $(depends)
	@$(CPP) $(kernel_include) -fPIC -c $< -o $@

%.o: %.c $(depends)
	@$(CC) $(kernel_include) -fPIC -c $< -o $@