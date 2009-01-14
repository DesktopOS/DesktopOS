cc_flags := 
link_flags := -L../library ../library/crt/crti.o /usr/src/build-gcc/i586-elf/libgcc/crtbegin.o ../library/crt/crt0.o
link_end := /usr/src/build-gcc/i586-elf/libgcc/crtend.o ../library/crt/crtn.o
headers := $(shell find ../user-include -name "*")
depends := $(headers) Makefile ../Makefile ../library/crt/crt0.o
standard_targets := attachdevice echo eject false fdisk Lights dir mount move pwd sleep time true ver del view info kill set startdriver systeminfo testsuite uncache uptime
standard_dirs := $(addprefix $(store_programs)/,$(standard_targets))


define standard_make_target
$(store_programs)/$(target): $(target)/$(target).o ../library/libDesktop.so ../library/libStandardC.so
	$(LINK) $(link_flags) -lDesktop -lStandardC $(target)/$(target).o $(link_end) -o $(store_programs)/$(target)
	$(STRIP) $(store_programs)/$(target)


endef


.PHONY: all

all: $(store_system)/System\ Loader $(store_system)/Command\ Shell $(standard_dirs) $(store_programs)/test $(store_programs)/test2

$(store_system)/System\ Loader: System\ Loader/init.o ../library/libDesktop.so
	$(LINK) $(link_flags) -lDesktop -lStandardC "System Loader/init.o" $(link_end) -o "$(store_system)/System Loader"
	$(STRIP) "$@"

$(store_system)/Command\ Shell: Command\ Shell/cmdshell.o ../library/libDesktop.so
	$(LINK) $(link_flags) -lDesktop -lStandardC "Command Shell/cmdshell.o" $(link_end) -o "$(store_system)/Command Shell"
	$(STRIP) "$@"

$(store_programs)/test: test/test.o
	$(LINK) $(link_flags) /usr/cross/i586-elf/lib/libsupc++.a /usr/cross/lib/gcc/i586-elf/4.3.2/libgcc.a -lDesktop -lStandardC test/test.o $(link_end) -o $(store_programs)/test
	$(STRIP) $@
	
$(store_programs)/test2: test2/test2.o ../library/libDesktop.so ../library/libStandardC.so ../library/libGraphics.so
	$(LINK) $(link_flags) -lDesktop -lStandardC test2/test2.o $(link_end) -o $(store_programs)/test2
	$(STRIP) $@

$(eval $(foreach target,$(standard_targets),$(standard_make_target)))

%.o: %.cpp $(depends)
	$(CPP) $(user_include) $(cc_flags) $(optimizations) -c "$<" -o "$@"

%.o: %.c $(depends)
	$(CC) $(user_include) $(cc_flags) $(optimizations) -c "$<" -o "$@"
