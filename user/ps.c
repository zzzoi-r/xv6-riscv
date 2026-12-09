#include "kernel/types.h"
#include "kernel/param.h"
#include "user/user.h"

static struct pinfo procs[NPROC];

static char *states[] = {
  [0] "UNUSED",
  [1] "USED",
  [2] "SLEEPING",
  [3] "RUNNABLE",
  [4] "RUNNING",
  [5] "ZOMBIE"
};

static void
print_str_pad(const char *s, int width)
{
  int len = strlen(s);
  printf("%s", s);
  for(int i = len; i < width; i++)
    printf(" ");
}

static void
print_uint64_pad(uint64 val, int width)
{
  char buf[24];
  char rev[24];
  int i = 0, j = 0;

  if(val == 0) {
    buf[i++] = '0';
  } else {
    while(val > 0) {
      rev[j++] = '0' + (val % 10);
      val /= 10;
    }
    while(j > 0)
      buf[i++] = rev[--j];
  }
  buf[i] = '\0';
  print_str_pad(buf, width);
}

int
main(int argc, char *argv[])
{
  int n = getprocs(procs, NPROC);
  if(n < 0) {
    fprintf(2, "ps: getprocs failed\n");
    exit(1);
  }

  print_str_pad("PID", 5);
  print_str_pad("PPID", 5);
  print_str_pad("STATE", 10);
  print_str_pad("SIZE", 7);
  print_str_pad("Q", 3);
  print_str_pad("WAIT", 6);
  print_str_pad("BURST", 7);
  print_str_pad("CONF", 6);
  printf("NAME\n");

  for(int i = 0; i < n; i++) {
    char *st = "UNKNOWN";
    if(procs[i].state >= 0 && procs[i].state <= 5)
      st = states[procs[i].state];

    print_uint64_pad(procs[i].pid, 5);
    print_uint64_pad(procs[i].ppid, 5);
    print_str_pad(st, 10);
    print_uint64_pad(procs[i].sz, 7);
    print_uint64_pad(procs[i].queue, 3);
    print_uint64_pad(procs[i].wait_ticks, 6);
    print_uint64_pad(procs[i].burst_time, 7);
    print_uint64_pad(procs[i].confidence, 6);
    printf("%s\n", procs[i].name);
  }

  exit(0);
}
