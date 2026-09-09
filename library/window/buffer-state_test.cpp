#include "buffer-state.h"
#include <cstdio>

int main() {
  using desktop::window::BufferState;
  BufferState buffers[2];
  int failures = 0;
  auto check = [&](bool condition) { failures += !condition; };
  int displayed = -1;
  for (int frame = 0; frame < 100; ++frame) {
    auto current = frame % 2;
    auto &buffer = buffers[current];
    check(buffer.acquire());
    check(!buffer.acquire());
    check(buffer.discard());
    check(buffer.acquire());
    check(buffer.writable());
    check(buffer.submit());
    check(!buffer.writable() && buffer.busy());
    check(!buffer.acquire() && !buffer.discard() && !buffer.release());
    check(buffer.present());
    check(!buffer.available() && !buffer.busy() && !buffer.writable());
    check(!buffer.acquire() && !buffer.discard());
    if (displayed >= 0) {
      check(buffers[displayed].release());
    }
    displayed = current;
  }
  auto &free = buffers[1 - displayed];
  check(free.acquire() && free.submit() && free.reject() && free.available());
  std::printf("Buffer ownership: %d failures\n", failures);
  return failures != 0;
}
