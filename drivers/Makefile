all_source := $(shell find . -name "*.cpp")
cc_flags := -I../kernel-include -shared -fPIC
link_flags := -L../kernel -lKernel -shared
objects := $(patsubst %.cpp,%.o,$(all_source))
targets := $(subst .,,$(notdir $(shell find . -type d -not -path "*.svn*")))
targets_dir := $(addprefix $(store_drivers)/,$(targets))
headers := $(shell find ../kernel-include -name "*")
depends := $(headers) Makefile ../Makefile


define make_target
$(store_drivers)/$(target): $(target)/$(target).o ../kernel/libKernel.so
	$(LINK) $(link_flags) $(target)/$(target).o -o $(store_drivers)/$(target)
	cp $(store_drivers)/$(target) $(disk_drivers)/$(target)


endef

.PHONY: all clean

all: $(targets_dir)

$(eval $(foreach target,$(targets),$(make_target)))

%.o: %.cpp $(depends)
	$(CC) $(standard_cpp) $(cc_flags) $(optimizations) -c $< -o $@
