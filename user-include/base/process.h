/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process control
 *   Desktop Base Library
 **********************************************************/
#pragma once

// The program's entry point, called once the library has finished setting up. It is declared here,
// rather than left to each program to write as it likes, because -ffreestanding tells the compiler
// that main is an ordinary function: it gets none of the special treatment a hosted implementation
// gives it, including being left unmangled. So the library and the program have to be given the
// same signature to agree on, and this is it.
extern "C" int main();

namespace desktop::base {

// Destroys the calling process with the given exit code and does not return. A program that returns
// from main is exited with its return value, so calling this is only needed to leave from somewhere
// else.
[[noreturn]] void exit(long code);
} // namespace desktop::base
