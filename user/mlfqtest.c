#include "kernel/types.h"
#include "kernel/param.h"
#include "user/user.h"

static struct pinfo pbuf[NPROC];

static void
show_queues(const char *tag)
{
  int n = getprocs(pbuf, NPROC);
  printf("\n--- %s (ticks=%d) ---\n", tag, uptime());
  printf("PID  PPID  Q  WAIT  BURST  CONF  NAME\n");
  for(int i = 0; i < n; i++) {
    printf("%d    %d     %d  %d     %d      %d     %s\n",
           pbuf[i].pid, pbuf[i].ppid, pbuf[i].queue,
           pbuf[i].wait_ticks, pbuf[i].burst_time,
           pbuf[i].confidence, pbuf[i].name);
  }
}

static void
spin_ticks(int duration)
{
  int start = uptime();
  volatile uint64 x = 0;
  while(uptime() - start < duration) {
    for(int i = 0; i < 10000; i++)
      x += i;
  }
}

int
main(int argc, char *argv[])
{
  printf("=== MLFQ Test Starting ===\n");
  show_queues("Initial state: init & sh in Q1, mlfqtest in Q3");

  // Part A: Aging test (Q3 -> Q2 after 800 ticks)
  printf("\n[Test 1] FCFS & Aging (wait > 800 ticks on CPUS=1)\n");
  int hog = fork();
  if(hog == 0) {
    // Runs first in Q3 (FCFS) and holds CPU for ~950 ticks
    spin_ticks(950);
    exit(0);
  }

  int aged = fork();
  if(aged == 0) {
    // Waits in Q3 until aging promotes it to Q2 at 800 ticks
    show_queues("After aging: promoted child should be in Q2");
    exit(0);
  }

  wait(0);
  wait(0);

  // Part B: Approximate SJF test in Q2
  printf("\n[Test 2] Approximate SJF in Q2 (short burst vs long burst)\n");
  int blocker = fork();
  if(blocker == 0) {
    // Holds Q3 for 850 ticks so both SJF children age into Q2 together
    spin_ticks(850);
    exit(0);
  }

  int p_short = fork();
  if(p_short == 0) {
    setsjf(0, 5, 90);
    int start = uptime();
    uint64 count = 0;
    while(uptime() - start < 250) {
      count++;
    }
    printf("SJF Short-Burst (burst=5,  conf=90) PID=%d work=%d\n", getpid(), (int)(count / 1000));
    exit(0);
  }

  int p_long = fork();
  if(p_long == 0) {
    setsjf(0, 50, 90);
    int start = uptime();
    uint64 count = 0;
    while(uptime() - start < 250) {
      count++;
    }
    printf("SJF Long-Burst  (burst=50, conf=90) PID=%d work=%d\n", getpid(), (int)(count / 1000));
    exit(0);
  }

  wait(0);
  wait(0);
  wait(0);

  printf("\n=== MLFQ Test Finished ===\n");
  exit(0);
}
