// Run the decoder on a log file directly on the PC, no ESP32 needed.
//   g++ -std=c++17 -O2 -Iinclude tools/host_test.cpp -o host_test && ./host_test logs/session1.log
#include <cstdarg>
#include <cstdio>
#include "carcore.h"

void hostLog(const char* fmt, ...) {
  va_list a;
  va_start(a, fmt);
  vprintf(fmt, a);
  va_end(a);
}

int main(int argc, char** argv) {
  if (argc < 2) { fprintf(stderr, "usage: host_test <candump.log>\n"); return 1; }
  FILE* fp = fopen(argv[1], "rb");
  if (!fp) { perror("open"); return 1; }
  CarDecoder car(hostLog);
  char line[512];
  Frame f;
  long n = 0;
  while (fgets(line, sizeof line, fp))
    if (parseCandump(line, f)) { car.handle(f); n++; }
  fclose(fp);
  car.printStatus();
  printf("frames: %ld, fuel total: %.4f L\n", n, car.fuelLitres());
  return 0;
}
