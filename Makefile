export
store := $(CURDIR)/floppy
store_system := $(store)/Desktop/System
store_drivers := $(store)/Desktop/Drivers
store_library := $(store)/Desktop/Libraries
store_programs := $(store)/Desktop/Utilities
standard_flags := -nostdlib -nostdinc -Wall -march=pentium-mmx -mtune=i686
optimizations := -O3
kernel_include := -I../kernel-include/stlport -I../kernel-include -I../kernel-include/include -I../kernel-include/include_next
standard_c := -ffreestanding
standard_cpp := 
standard_ld :=
standard_asm := -f elf
CC := i586-elf-gcc $(standard_flags) $(standard_c)
CPP := i586-elf-g++ $(standard_flags) $(standard_cpp)
LINK := i586-elf-ld $(standard_ld)
ASM := nasm $(standard_asm)

.PHONY: floppy build clean

floppy:
	@make --directory=kernel -s
	@make --directory=drivers -s
	@make --directory=library -s
	@make --directory=programs -s
	@if [ ! -d $(volume) ]; then cp -f "Grub Floppy.img" DesktopOS.img; hdiutil attach DesktopOS.img; fi
	@cp -R floppy/ /Volumes/DESKTOPOS
	@hdiutil eject /Volumes/DESKTOPOS

build:
	@make --directory=kernel -s
	@make --directory=drivers -s
	@make --directory=library -s
	@make --directory=programs -s

clean:
	@find . -name "*.o" -exec rm {} \;
