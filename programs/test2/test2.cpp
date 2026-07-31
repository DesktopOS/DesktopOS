/****************************************
 * Desktop Operating System
 * Version 1.0 Alpha
 * Copyright Andrew Harper
 *
 * Test program
 * Desktop Core Application
 ****************************************/

#include "test2.h"
#include <desktop.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
using namespace Desktop;

Coordinator *coordinate;

void rideTime() {
  int milliseconds = (rand() % 5 + 1) * 1000;
  printf("Riding for %d seconds\n", milliseconds / 1000);
  Sleep(milliseconds);
}

void walkAround() {
  int milliseconds = (rand() % 10 + 1) * 1000;
  printf("Walking around for %d seconds\n", milliseconds / 1000);
  Sleep(milliseconds);
}

Coordinator::Coordinator(int max) {
  in = 0;
  out = 0;
  buffer = new int[max];
  BUFFER_SIZE = max;
  mutex = CreateSemaphore(0, false, CREATE_ONLY, 1);
  empty = CreateSemaphore(0, false, CREATE_ONLY, max);
  full = CreateSemaphore(0, false, CREATE_ONLY, 0);

  for (int i = 1; i <= max; i++) {
    returnCar(i);
  }
}

int Coordinator::getInLine() {
  full.Wait();
  mutex.Wait();

  int car = buffer[out];
  out = (out + 1) % BUFFER_SIZE;

  mutex.Release();
  empty.Release();

  return car;
}

void Coordinator::returnCar(int car) {
  empty.Wait();
  mutex.Wait();

  buffer[in] = car;
  in = (in + 1) % BUFFER_SIZE;

  mutex.Release();
  full.Release();
}

Rider::Rider(Coordinator *coord, int threadid) {
  c = coord;
  id = threadid;
}

static void riderStart() {
  static int id = 1;
  Rider *r = new Rider(coordinate, id++);
  r->run();
}

void Rider::run() {
  int car;

  while (true) {
    printf("Rider %d is walking around the park.\n", id);
    walkAround();
    printf("Rider %d is waiting in line.\n", id);
    car = c->getInLine();
    printf("Rider %d is riding in car %d.\n", id, car);
    rideTime();
    printf("Rider %d is returning car %d.\n", id, car);
    c->returnCar(car);
  }
}

int main(int argc, char *argv[]) {
  while (1)
    ;
  coordinate = new Coordinator(atoi(argv[1]));
  int riders = atoi(argv[2]);

  for (int i = 0; i < riders; i++)
    CreateThread(&riderStart);

  Sleep(atoi(argv[3]) * 1000);
  GetCurrentProcess()->Terminate();
}
