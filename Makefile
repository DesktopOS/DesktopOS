export
volume := /Volumes/DESKTOPOS
disk_system := $(volume)/Desktop/System
disk_library := $(volume)/Desktop/Libraries
disk_drivers := $(volume)/Desktop/Drivers
disk_programs := $(volume)/Desktop/Utilities
store := $(CURDIR)/floppy
store_system := $(store)/Desktop/System
store_drivers := $(store)/Desktop/Drivers
store_library := $(store)/Desktop/Libraries
store_programs := $(store)/Desktop/Utilities
standard_flags := -nostdlib -nostdinc -fno-exceptions -Wall -march=pentium-mmx -mtune=i686
optimizations := -O3
standard_c := -ffreestanding
standard_cpp := -fno-rtti -fno-threadsafe-statics
standard_ld := -L/usr/cross/lib/gcc/i586-elf/4.2.3 -lgcc
standard_asm := -f elf
CC := i586-elf-gcc $(standard_flags)
LINK := i586-elf-ld $(standard_ld)
ASM := nasm $(standard_asm)

.PHONY:	floppy clean copyall

floppy:
	@if [ ! -d $(volume) ]; then hdiutil attach DesktopOS.img; fi
	@make --directory=kernel -s
	@make --directory=drivers -s
	@make --directory=library -s
	@make --directory=programs -s
	#@find /Volumes/DESKTOPOS -name ".*" -exec rm -rf {} \;
	@hdiutil eject /Volumes/DESKTOPOS

copyall:
	@if [ ! -d $(volume) ]; then hdiutil attach DesktopOS.img; fi
	@make --directory=kernel -s
	@make --directory=drivers -s
	@make --directory=library -s
	@make --directory=programs -s
	@cp -R floppy/ /Volumes/DESKTOPOS
	@hdiutil eject /Volumes/DESKTOPOS

clean:
	@find . -name "*.o" -exec rm {} \;
