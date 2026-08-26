/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Standard input fixture
 *   Desktop Core Program
 **********************************************************/
#include <base/process.h>
#include <stdio.h>

// Test launches this with streams it serves itself. Going through stdio rather than Stream directly
// is the point: a line that comes back out has crossed the Loader, the auxiliary vector, libc and
// the descriptor table on its way in.
int main(int, char *[], char *[]) {
  char line[128];
  if (!fgets(line, sizeof(line), stdin)) {
    return 1;
  }

  printf("Echo: %s", line);
  return 0;
}
