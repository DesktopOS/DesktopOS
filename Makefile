export
store := $(CURDIR)/binaries
store_system := $(store)/Desktop/System
store_drivers := $(store)/Desktop/Drivers
store_library := $(store)/Desktop/Libraries
store_programs := $(store)/Desktop/Utilities

kernel_include := -I../kernel-include -I../common-include -I../common-include/libcxx -I../common-include/musl -I../common-include/musl/x86_64
user_include := -I../user-include -I../common-include
standard_flags := -integrated-as -march=core2 -target x86_64-pc-elf -O3 -g
preproc_flags := $(standard_flags) -mno-red-zone -ffreestanding -fexceptions -D_LIBCPP_HAS_MUSL_LIBC -D_LIBCPP_HAS_THREAD_API_PTHREAD -D__CLANG_MAX_ALIGN_T_DEFINED -D__need_size_t -D__ELF__ -DDBG
c_flags := $(preproc_flags) -nostdlibinc -fvisibility=hidden
kernel_flags := -mcmodel=large -D_LIBCPP_BUILDING_LIBRARY -DLIBCXX_BUILDING_LIBCXXABI -DKERNEL

As := clang $(standard_flags) -c
AS := clang $(preproc_flags) -c
CC := clang $(c_flags)
CPP := clang $(c_flags) -std=gnu++1z -Wall
ASM := nasm -f elf64 -Fdwarf
LD := /opt/homebrew/bin/x86_64-elf-ld
LINK := $(LD) $(standard_ld)
OBJCOPY := /opt/homebrew/bin/x86_64-elf-objcopy

.PHONY: hd grubhd floppy build clean

hd:
	@make -j --directory=kernel
	@make -j --directory=drivers
#	@make --directory=library -s
#	@make --directory=programs -s
	@hdid -section 2048 -imagekey diskimage-class=CRawDiskImage hd.img
	@cp -R binaries/* /Volumes/DesktopHD/
	@hdiutil detach /Volumes/DesktopHD

grubhd:
	sudo grub-mkimage --output=desktopcore.img --format=i386-pc biosdisk fat part_msdos
	sudo cp desktopcore.img /boot/grub/
	sudo grub-setup --core-image=desktopcore.img /dev/loop3
	sudo losetup -d /dev/loop3
	sudo mv ~/flat-flat.vmdk /mnt/hgfs/VM/
	sudo cp /usr/lib/grub/i386-pc/*.mod /mnt/DesktopHD/boot/grub/

build:
	@make --directory=kernel
	@make --directory=drivers
	@make --directory=library
	@make --directory=programs

clean:
	@find . -name "*.o" -exec rm {} \;
	@find . -name "*.so" -exec rm {} \;
