#include "kernel/types.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{
  printf("=== CFS Test Starting ===\n");

  // 1. Test invalid setnice arguments
  int r1 = setnice(getpid(), -21);
  int r2 = setnice(getpid(), 20);
  int r3 = setnice(99999, 0);
  printf("[Test 1] Invalid setnice: nice=-21 -> %d, nice=20 -> %d, pid=99999 -> %d\n", r1, r2, r3);
  if(r1 == -1 && r2 == -1 && r3 == -1)
    printf("PASS: Invalid setnice arguments rejected.\n");
  else
    printf("FAIL: Invalid setnice arguments not rejected.\n");

  // 2. Fair share test with nice = 0, 5, 10
  printf("\n[Test 2] CPU work share (duration = 300 ticks)\n");
  printf("Expected weight ratios on CFS: nice=0 (1024) : nice=5 (335) : nice=10 (110) ~= 9.3 : 3.06 : 1\n");
  printf("Expected ratios on RR:         1 : 1 : 1\n\n");

  int nices[3] = {0, 5, 10};
  int end_tick = uptime() + 300;

  for(int i = 0; i < 3; i++) {
    int pid = fork();
    if(pid == 0) {
      if(setnice(getpid(), nices[i]) < 0) {
        printf("FAIL: setnice failed for pid=%d\n", getpid());
        exit(1);
      }
      volatile uint64 count = 0;
      while(uptime() < end_tick) {
        count++;
      }
      printf("PID=%d  nice=%d  work=%d\n", getpid(), nices[i], (int)(count / 1000));
      exit(0);
    }
  }

  for(int i = 0; i < 3; i++)
    wait(0);

  printf("\n=== CFS Test Finished ===\n");
  exit(0);
}
