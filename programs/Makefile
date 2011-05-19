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
	$(OBJCOPY) --only-keep-debug $(store_programs)/$(target) ../symbols/$(target).dbg
	$(OBJCOPY) --strip-debug $(store_programs)/$(target)
	$(OBJCOPY) --add-gnu-debuglink=../symbols/$(target).dbg $(store_programs)/$(target)


endef


.PHONY: all

all: $(store_system)/System\ Loader $(store_system)/Command\ Shell $(standard_dirs) $(store_programs)/test $(store_programs)/test2

$(store_system)/System\ Loader: System\ Loader/init.o
	$(LINK) $(link_flags) -lDesktop -lStandardC "System Loader/init.o" $(link_end) -o "$(store_system)/System Loader"
	$(OBJCOPY) --only-keep-debug "$@" "../symbols/System Loader.dbg"
	$(OBJCOPY) --strip-debug "$@"
	$(OBJCOPY) --add-gnu-debuglink="../symbols/System Loader.dbg" "$@" 

$(store_system)/Command\ Shell: Command\ Shell/cmdshell.o
	$(LINK) $(link_flags) -lDesktop -lStandardC "Command Shell/cmdshell.o" $(link_end) -o "$(store_system)/Command Shell"
	$(OBJCOPY) --only-keep-debug "$@" "../symbols/Command Shell.dbg"
	$(OBJCOPY) --strip-debug "$@"
	$(OBJCOPY) --add-gnu-debuglink="../symbols/Command Shell.dbg" "$@" 

$(store_programs)/test: test/test.o
	$(LINK) $(link_flags) /usr/cross/i586-elf/lib/libsupc++.a /usr/cross/lib/gcc/i586-elf/4.5.2/libgcc.a -lDesktop -lStandardC test/test.o $(link_end) -o $(store_programs)/test
	$(OBJCOPY) --only-keep-debug $@ ../symbols/test.dbg
	$(OBJCOPY) --strip-debug $@
	$(OBJCOPY) --add-gnu-debuglink=../symbols/test.dbg $@ 
	
$(store_programs)/test2: test2/test2.o
	$(LINK) $(link_flags) -lDesktop -lStandardC test2/test2.o $(link_end) -o $(store_programs)/test2
	$(OBJCOPY) --only-keep-debug $@ ../symbols/test2.dbg
	$(OBJCOPY) --strip-debug $@
	$(OBJCOPY) --add-gnu-debuglink=../symbols/test2.dbg $@ 

$(eval $(foreach target,$(standard_targets),$(standard_make_target)))

%.o: %.cpp $(depends)
	$(CPP) $(user_include) $(cc_flags) $(optimizations) -c "$<" -o "$@"

%.o: %.c $(depends)
	$(CC) $(user_include) $(cc_flags) $(optimizations) -c "$<" -o "$@"
