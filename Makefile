export
store := $(CURDIR)/floppy
store_system := $(store)/Desktop/System
store_drivers := $(store)/Desktop/Drivers
store_library := $(store)/Desktop/Libraries
store_programs := $(store)/Desktop/Utilities
standard_flags := -nostdlib -nostdinc -Wall -march=pentium-mmx -mtune=i686 -ggdb
optimizations := -O3
kernel_include := -I../kernel-include/stlport -I../kernel-include -I../kernel-include/include -I../kernel-include/include_next
user_include := -I../user-include/stlport -I../user-include -I../user-include/include -I../user-include/include_next
standard_c := -ffreestanding
standard_cpp := 
standard_ld :=
standard_asm := -f elf
CC := i586-elf-gcc $(standard_flags) $(standard_c)
CPP := i586-elf-g++ $(standard_flags) $(standard_cpp)
LINK := i586-elf-ld $(standard_ld)
ASM := nasm $(standard_asm)
STRIP := i586-elf-strip
OBJCOPY := i586-elf-objcopy

.PHONY: floppy build clean

floppy:
	@make --directory=kernel -s
	@make --directory=drivers -s
	@make --directory=library -s
	@make --directory=programs -s
	@cp -f "Grub Floppy.img" DesktopOS.img
	#@hdiutil attach DesktopOS.img
	@sudo mount -o loop DesktopOS.img /mnt/Floppy 
	@sudo cp -R floppy/* /mnt/Floppy
	@sudo umount /mnt/Floppy
	#@hdiutil eject /Volumes/DESKTOPOS

build:
	@make --directory=kernel -s
	@make --directory=drivers -s
	@make --directory=library -s
	@make --directory=programs -s

clean:
	@find . -name "*.o" -exec rm {} \;
