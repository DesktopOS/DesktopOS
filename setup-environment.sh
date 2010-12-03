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
../binutils-*/configure --target=$TARGET --prefix=$PREFIX --disable-nls
make all
make install

# Build GCC
export PATH=$PATH:$PREFIX/bin
cd ../build-gcc
../gcc-*/configure --target=$TARGET --prefix=$PREFIX --disable-nls --enable-languages=c,c++ --with-newlib --without-headers
make all-gcc
make install-gcc

# Build libgcc
make all-target-libgcc

# Build newlib
cd ../build-newlib
../newlib-*/configure --target=$TARGET --prefix=$PREFIX
make
make install

# Build libstdc++
cd ../build-gcc
make
make install