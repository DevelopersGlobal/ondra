#include <stdio.h>
int main(void) {
  long count = 0;
  for (long n = 2; n < 5000000; n++) {
    int prime = 1;
    for (long d = 2; d * d <= n; d++) if (n % d == 0) { prime = 0; break; }
    count += prime;
  }
  printf("%ld\n", count);
}
