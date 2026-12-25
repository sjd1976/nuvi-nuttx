#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(int argc, char *argv[])
{
  struct timespec ts;
  int *buf;
  int a = 1390;
  int b = 17;
  double s;
  double c;
  double r;

  printf("hello ELF from /mnt/garmin/bin! argc=%d\n", argc);
  for (int i = 0; i < argc; i++)
    {
      printf("  argv[%d]=%s\n", i, argv[i]);
    }

  printf("div: %d / %d = %d rem %d\n", a, b, a / b, a % b);

  s = sin(1.0);
  c = cos(1.0);
  r = sqrt(s * s + c * c);
  printf("math: sin^2+cos^2 sqrt = %.6f\n", r);

  buf = malloc(1024 * sizeof(int));
  if (buf == NULL)
    {
      printf("malloc failed!\n");
      return 1;
    }

  buf[0] = 42;
  buf[1023] = 1390;
  printf("heap: buf[0]=%d buf[1023]=%d\n", buf[0], buf[1023]);
  free(buf);

  clock_gettime(CLOCK_MONOTONIC, &ts);
  printf("uptime: %ld.%03ld s\n", (long)ts.tv_sec, ts.tv_nsec / 1000000L);
  return 0;
}
