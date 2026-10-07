#include "buffer-state.h"
#include <cstdio>

int main() {
  using desktop::window::BufferState;
  BufferState buffers[2];
  int failures = 0;
  auto check = [&](bool condition) { failures += !condition; };
  int displayed = -1;
  uint64_t commits = 0;
  for (int frame = 0; frame < 100; ++frame) {
    auto current = frame % 2;
    auto &buffer = buffers[current];
    check(buffer.acquire());
    // Two buffers alternate, so each holds the image of two commits ago once both have one.
    check(buffer.age(commits, 1) == (frame < 2 ? 0u : 2u));
    check(!buffer.acquire());
    check(buffer.discard());
    check(buffer.age(commits, 1) == 0);
    check(buffer.acquire());
    check(buffer.writable());
    check(buffer.submit());
    check(!buffer.writable() && buffer.busy());
    check(!buffer.acquire() && !buffer.discard() && !buffer.release());
    check(buffer.present(++commits, 1));
    check(buffer.age(commits, 1) == 1 && buffer.age(commits, 2) == 0);
    check(!buffer.available() && !buffer.busy() && !buffer.writable());
    check(!buffer.acquire() && !buffer.discard());
    if (displayed >= 0) {
      check(buffers[displayed].release());
      check(buffers[displayed].age(commits, 1) == 2);
    }
    displayed = current;
  }
  auto &free = buffers[1 - displayed];
  check(free.age(commits, 1) == 2);
  check(free.acquire() && free.submit() && free.reject() && free.available());
  check(free.age(commits, 1) == 0);
  std::printf("Buffer ownership: %d failures\n", failures);
  return failures != 0;
}
