export
store := $(CURDIR)/binaries
store_system := $(store)/Desktop/System
store_drivers := $(store)/Desktop/Drivers
store_library := $(store)/Desktop/Libraries
store_programs := $(store)/Desktop/Utilities
#standard_flags := -nostdlibinc -mcmodel=kernel -mno-red-zone -march=nocona -mtune=generic -ccc-host-triple x86_64-pc-elf -ffreestanding -O0 -g -fexceptions
standard_flags := -integrated-as -nostdlibinc -m32 -march=i686 -mtune=generic -ccc-host-triple i386-pc-elf -ffreestanding -O0 -g -fexceptions -fvisibility=hidden
kernel_include := -I../kernel-include -I../kernel-include/std -I../common-include
user_include := -I../user-include -I../user-include/std -I../common-include
standard_c := -fexceptions
standard_cpp := -std=gnu++11 -Wall
standard_ld :=
#standard_asm := -f elf64 -gdwarf2
standard_asm := -f elf -gdwarf2
CC := clang $(standard_flags) $(standard_c)
CPP := clang $(standard_flags) $(standard_cpp)
LD := /usr/local/bin/i386-elf-ld
LINK := $(LD) $(standard_ld)
ASM := /usr/local/bin/yasm $(standard_asm)
OBJCOPY := /usr/local/bin/i386-elf-objcopy

.PHONY: hd grubhd floppy build clean

hd:
	@make -j4 --directory=kernel
	@make -j4 --directory=drivers
#	@make --directory=library -s
#	@make --directory=programs -s
	@hdid -section 2048 -imagekey diskimage-class=CRawDiskImage "/Users/Andrew/Documents/Virtual Machines/DesktopOS/DesktopOS-flat.vmdk"
	@cp -R binaries/* /Volumes/DesktopHD/
	@hdiutil detach /Volumes/DesktopHD

grubhd:
	sudo mv /mnt/hgfs/VM/DesktopOS-flat.vmdk ~/
	sudo losetup /dev/loop3 ~/DesktopOS-flat.vmdk
	sudo grub-mkimage --output=desktopcore.img --format=i386-pc biosdisk fat part_msdos
	sudo cp desktopcore.img /boot/grub/
	sudo grub-setup --core-image=desktopcore.img /dev/loop3
	sudo losetup -d /dev/loop3
	sudo mv ~/DesktopOS-flat.vmdk /mnt/hgfs/VM/
	sudo cp /usr/lib/grub/i386-pc/*.mod /mnt/DesktopHD/boot/grub/

floppy:
	@make --directory=kernel
#	@make --directory=drivers -s
#	@make --directory=library -s
#	@make --directory=programs -s
	@cp -f "Grub Floppy.img" ~/DesktopOS.img
	@sudo mount -o loop ~/DesktopOS.img /mnt/Floppy 
	@sudo cp -R floppy/* /mnt/Floppy
	@sudo umount /mnt/Floppy
	@cp ~/DesktopOS.img /mnt/hgfs/DesktopOS/

build:
	@make --directory=kernel
	@make --directory=drivers
	@make --directory=library
	@make --directory=programs

clean:
	@find . -name "*.o" -exec rm {} \;
	@find . -name "*.so" -exec rm {} \;
