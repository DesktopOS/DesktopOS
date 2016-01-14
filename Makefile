export
store := $(CURDIR)/binaries
store_system := $(store)/Muon/System
store_drivers := $(store)/Muon/Drivers
store_library := $(store)/Muon/Libraries
store_programs := $(store)/Muon/Utilities
standard_flags := -integrated-as -nostdlibinc -mcmodel=kernel -march=core2 -mtune=generic -mno-red-zone -target x86_64-pc-elf -ffreestanding -O0 -g -fexceptions -fvisibility=hidden
standard_flags := $(standard_flags) -D_LIBCPP_HAS_MUSL_LIBC -DLIBCXX_BUILDING_LIBCXXABI -D__CLANG_MAX_ALIGN_T_DEFINED -DAMD64
kernel_include := -I../kernel-include -I../common-include -I../common-include/libcxx -I../common-include/musl -I../common-include/musl/x86_64
user_include := -I../user-include -I../user-include/std -I../common-include
standard_c := -DDBG
standard_cpp := -std=gnu++11 -Wall -DDBG
standard_ld :=
standard_asm := -f elf64 -Fdwarf
AS := /usr/local/bin/x86_64-elf-as
CC := clang $(standard_flags) $(standard_c)
CPP := clang $(standard_flags) $(standard_cpp)
LD := /usr/local/bin/x86_64-elf-ld
LINK := $(LD) $(standard_ld)
ASM := nasm $(standard_asm)
OBJCOPY := /usr/local/bin/x86_64-elf-objcopy

.PHONY: hd grubhd floppy build clean

hd:
	@make -j4 --directory=kernel
#	@make -j4 --directory=drivers
#	@make --directory=library -s
#	@make --directory=programs -s
	@hdid -section 2048 -imagekey diskimage-class=CRawDiskImage "/Users/Andrew/Documents/Virtual Machines/Muon.vmwarevm/Muon-flat.vmdk"
	@cp -R binaries/* /Volumes/MuonHD/
	@hdiutil detach /Volumes/MuonHD

grubhd:
	sudo grub-mkimage --output=desktopcore.img --format=i386-pc biosdisk fat part_msdos
	sudo cp desktopcore.img /boot/grub/
	sudo grub-setup --core-image=desktopcore.img /dev/loop3
	sudo losetup -d /dev/loop3
	sudo mv ~/flat-flat.vmdk /mnt/hgfs/VM/
	sudo cp /usr/lib/grub/i386-pc/*.mod /mnt/MuonHD/boot/grub/

build:
	@make --directory=kernel
	@make --directory=drivers
	@make --directory=library
	@make --directory=programs

clean:
	@find . -name "*.o" -exec rm {} \;
	@find . -name "*.so" -exec rm {} \;
