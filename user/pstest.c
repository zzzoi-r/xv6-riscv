#include "kernel/types.h"
#include "kernel/param.h"
#include "user/user.h"

static struct pinfo buf[NPROC];

static char *states[] = {
  [0] "UNUSED",
  [1] "USED",
  [2] "SLEEPING",
  [3] "RUNNABLE",
  [4] "RUNNING",
  [5] "ZOMBIE"
};

int
main(int argc, char *argv[])
{
  int parent_pid = getpid();
  int c1, c2;

  printf("=== pstest: starting (parent PID=%d) ===\n", parent_pid);

  c1 = fork();
  if(c1 < 0) {
    fprintf(2, "pstest: fork c1 failed\n");
    exit(1);
  }
  if(c1 == 0) {
    pause(50);
    exit(0);
  }

  c2 = fork();
  if(c2 < 0) {
    fprintf(2, "pstest: fork c2 failed\n");
    exit(1);
  }
  if(c2 == 0) {
    pause(50);
    exit(0);
  }

  pause(5);

  // Test 1: max greater than active process count
  int n_large = getprocs(buf, NPROC);
  printf("\n[Test 1] getprocs(buf, %d) returned %d\n", NPROC, n_large);
  if(n_large < 0) {
    printf("FAIL: getprocs failed\n");
    exit(1);
  }

  int found_c1 = 0, found_c2 = 0;
  for(int i = 0; i < n_large; i++) {
    char *st = (buf[i].state >= 0 && buf[i].state <= 5) ? states[buf[i].state] : "UNKNOWN";
    printf("  PID=%d  PPID=%d  STATE=%s  SIZE=%d  NAME=%s\n",
           buf[i].pid, buf[i].ppid, st, (int)buf[i].sz, buf[i].name);
    if(buf[i].pid == c1 && buf[i].ppid == parent_pid)
      found_c1 = 1;
    if(buf[i].pid == c2 && buf[i].ppid == parent_pid)
      found_c2 = 1;
  }

  if(found_c1 && found_c2)
    printf("PASS: Both children found with correct PID and PPID.\n");
  else
    printf("FAIL: Children not found properly!\n");

  // Test 2: max smaller than active process count
  int small_max = 2;
  int n_small = getprocs(buf, small_max);
  printf("\n[Test 2] getprocs(buf, %d) returned %d\n", small_max, n_small);
  if(n_small == small_max)
    printf("PASS: Returned exactly max=%d entries.\n", small_max);
  else
    printf("FAIL: Expected %d, got %d.\n", small_max, n_small);

  // Test 3: invalid arguments
  int n_neg = getprocs(buf, -1);
  int n_null = getprocs(0, 5);
  printf("\n[Test 3] Invalid args: max=-1 -> %d, buf=0 -> %d\n", n_neg, n_null);
  if(n_neg == -1 && n_null == -1)
    printf("PASS: Invalid arguments rejected with -1.\n");
  else
    printf("FAIL: Invalid arguments were not rejected.\n");

  wait(0);
  wait(0);
  printf("\n=== pstest: finished ===\n");
  exit(0);
}
