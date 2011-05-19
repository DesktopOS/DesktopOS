#!/bin/bash

# Create directories and set permissions
sudo mkdir /mnt/Floppy
cd /usr
sudo mkdir cross
sudo chown andrew cross
mkdir src/build-gcc
mkdir src/build-newlib
mkdir src/build-binutils

# Set environment variables
export PREFIX=/usr/cross
export TARGET=i586-elf

# Install dependencies
sudo apt-get install texinfo
sudo apt-get install libgmp3-dev
sudo apt-get install libmpfr-dev
sudo apt-get install libmpc-dev
sudo apt-get install nasm

# Build binutils
cd src/build-binutils
../binutils-*/configure --target=$TARGET --prefix=$PREFIX --disable-nls --enable-shared
make all
make install

# Build GCC
export PATH=$PATH:$PREFIX/bin
cd ../build-gcc
../gcc-*/configure --target=$TARGET --prefix=$PREFIX --disable-nls --enable-languages=c,c++ --with-newlib --without-headers --enable-shared
make all-gcc
make install-gcc

# Build libgcc
make all-target-libgcc

# Build newlib
cd ../build-newlib
../newlib-*/configure --target=$TARGET --prefix=$PREFIX --enable-shared
make
make install

# Build libstdc++
cd ../build-gcc
make
make install

cd gcc
/usr/src/build-gcc/./gcc/xgcc -B/usr/src/build-gcc/./gcc/ -B/usr/cross/i586-elf/bin/ -B/usr/cross/i586-elf/lib/ -isystem /usr/cross/i586-elf/include -isystem /usr/cross/i586-elf/sys-include    -O2  -DIN_GCC -DCROSS_DIRECTORY_STRUCTURE  -W -Wall -Wwrite-strings -Wcast-qual -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition  -isystem ./include  -I. -I/usr/src/build-gcc/i586-elf/libgcc -I../../gcc-4.5.2/gcc -I../../gcc-4.5.2/gcc//usr/src/build-gcc/i586-elf/libgcc -I../../gcc-4.5.2/gcc/../include -I../../gcc-4.5.2/gcc/../libcpp/include  -I../../gcc-4.5.2/gcc/../libdecnumber -I../../gcc-4.5.2/gcc/../libdecnumber/dpd -I../libdecnumber    -g -O2 -g0 -finhibit-size-directive -fno-inline -fno-exceptions -fno-zero-initialized-in-bss -fno-toplevel-reorder -fno-tree-vectorize -Dinhibit_libc -DPIC -fPIC -c ../../gcc-4.5.2/gcc/crtstuff.c -DCRT_BEGIN -DCRTSTUFFS_O -o crtbeginS.o
/usr/src/build-gcc/./gcc/xgcc -B/usr/src/build-gcc/./gcc/ -B/usr/cross/i586-elf/bin/ -B/usr/cross/i586-elf/lib/ -isystem /usr/cross/i586-elf/include -isystem /usr/cross/i586-elf/sys-include    -O2  -DIN_GCC -DCROSS_DIRECTORY_STRUCTURE  -W -Wall -Wwrite-strings -Wcast-qual -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition  -isystem ./include  -I. -I/usr/src/build-gcc/i586-elf/libgcc -I../../gcc-4.5.2/gcc -I../../gcc-4.5.2/gcc//usr/src/build-gcc/i586-elf/libgcc -I../../gcc-4.5.2/gcc/../include -I../../gcc-4.5.2/gcc/../libcpp/include  -I../../gcc-4.5.2/gcc/../libdecnumber -I../../gcc-4.5.2/gcc/../libdecnumber/dpd -I../libdecnumber    -g -O2 -g0 -finhibit-size-directive -fno-inline -fno-exceptions -fno-zero-initialized-in-bss -fno-toplevel-reorder -fno-tree-vectorize -Dinhibit_libc -DPIC -fPIC -c ../../gcc-4.5.2/gcc/crtstuff.c -DCRT_END -DCRTSTUFFS_O -o crtendS.o