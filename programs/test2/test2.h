#ifndef TEST2_H_
#define TEST2_H_
#include <desktop.h>

class Coordinator {
public:
  int BUFFER_SIZE;
  int *buffer;
  int in, out;
  Desktop::Semaphore empty, full, mutex;

  Coordinator(int max);
  int getInLine();
  void returnCar(int car);
};

class Rider {
public:
  int id;
  Coordinator *c;

  Rider(Coordinator *coord, int threadid);
  void run();
};

#endif /*TEST2_H_*/
