cc_flags := -I../library/include -I../library/include/StandardC++
link_flags := -L../library ../library/start.o
headers := $(shell find ../library/include -name "*")
depends := $(headers) Makefile ../Makefile ../library/start.o
standard_targets := attachdevice echo eject false fdisk Lights dir mount move pwd sleep time true ver del view info kill set startdriver systeminfo testsuite uncache uptime
standard_dirs := $(addprefix $(store_programs)/,$(standard_targets))


define standard_make_target
$(store_programs)/$(target): $(target)/$(target).o ../library/libDesktop.so ../library/libStandardC.so
	$(LINK) $(link_flags) -lDesktop -lStandardC $(target)/$(target).o -o $(store_programs)/$(target)
	cp $(store_programs)/$(target) $(disk_programs)/$(target)


endef


.PHONY: all

all: $(store_system)/System\ Loader $(store_system)/Command\ Shell $(standard_dirs) $(store_programs)/test $(store_programs)/test2

$(store_system)/System\ Loader: System\ Loader/init.o ../library/libDesktop.so
	$(LINK) $(link_flags) -lDesktop -lStandardC "System Loader/init.o" -o "$(store_system)/System Loader"
	cp "$(store_system)/System Loader" "$(disk_system)/System Loader"

$(store_system)/Command\ Shell: Command\ Shell/cmdshell.o ../library/libDesktop.so
	$(LINK) $(link_flags) -lDesktop -lStandardC "Command Shell/cmdshell.o" -o "$(store_system)/Command Shell"
	cp "$(store_system)/Command Shell" "$(disk_system)/Command Shell"

$(store_programs)/test: test/test.o
	$(LINK) $(link_flags) -lDesktop -lStandardC test/test.o -o $(store_programs)/test
	cp $(store_programs)/test $(disk_programs)/test
	
$(store_programs)/test2: test2/test2.o ../library/libDesktop.so ../library/libStandardC.so ../library/libGraphics.so
	$(LINK) $(link_flags) -lDesktop -lStandardC test2/test2.o -o $(store_programs)/test2
	cp $(store_programs)/test2 $(disk_programs)/test2

$(eval $(foreach target,$(standard_targets),$(standard_make_target)))

%.o: %.cpp $(depends)
	$(CC) $(standard_cpp) $(cc_flags) $(optimizations) -c "$<" -o "$@"

%.o: %.c $(depends)
	$(CC) $(standard_c) $(cc_flags) $(optimizations) -c "$<" -o "$@"
