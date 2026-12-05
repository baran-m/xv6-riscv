#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/pinfo.h"
#include "user/user.h"

static void
show_procs(char *title)
{
  static struct pinfo infos[64];
  int n = getprocs(infos, 64);

  printf("\n--- %s ---\n", title);
  printf("PID\tPPID\tSTATE\tNAME\tQLVL\tWAIT\tBURST\tCONF\n");
  for (int i = 0; i < n; i++) {
    char *st;
    switch (infos[i].state) {
      case 2: st = "SLEEP"; break;
      case 3: st = "READY"; break;
      case 4: st = "RUN  "; break;
      default: st = "OTHER"; break;
    }
    printf("%d\t%d\t%s\t%s\t%d\t%d\t%d\t%d\n",
           infos[i].pid, infos[i].ppid, st, infos[i].name,
           infos[i].queue_level, infos[i].wait_ticks,
           infos[i].burst_time, infos[i].confidence);
  }
}

int
main(int argc, char *argv[])
{
  printf("=== MLFQ Scheduler Test ===\n");
  show_procs("Step 1: Initial state (init & sh must be in QLVL 0)");

  int start = uptime();

  // Child 1: holds CPU in FCFS (queue 2) for ~850 ticks so Children 2 & 3 age to queue 1
  int p1 = fork();
  if (p1 == 0) {
    int c = 0;
    volatile int dummy = 0;
    while (uptime() - start < 850) {
      for (int k = 0; k < 10000; k++)
        dummy++;
      c++;
    }
    printf("\nChild 1 (FCFS holder, pid=%d) finished at tick %d, batches=%d\n",
           getpid(), uptime() - start, c);
    exit(0);
  }
  setburst(p1, 20, 80);

  // Child 2: shorter burst_time (5), high confidence (90)
  int p2 = fork();
  if (p2 == 0) {
    int c = 0;
    volatile int dummy = 0;
    int printed = 0;
    while (uptime() - start < 1100) {
      if (!printed) {
        show_procs("Step 3: After Aging (Children 2 & 3 promoted to QLVL 1 - SJF)");
        printed = 1;
      }
      for (int k = 0; k < 5000; k++)
        dummy++;
      c++;
    }
    printf("Child 2 (short burst=5, conf=90, pid=%d) counter=%d\n", getpid(), c);
    exit(0);
  }
  setburst(p2, 5, 90);

  // Child 3: longer burst_time (10), high confidence (90)
  int p3 = fork();
  if (p3 == 0) {
    int c = 0;
    volatile int dummy = 0;
    while (uptime() - start < 1100) {
      for (int k = 0; k < 5000; k++)
        dummy++;
      c++;
    }
    printf("Child 3 (long burst=10, conf=90, pid=%d) counter=%d\n", getpid(), c);
    exit(0);
  }
  setburst(p3, 10, 90);

  // Parent is still running in queue 2 (non-preemptive), so children are READY in queue 2
  show_procs("Step 2: Newly forked children start in QLVL 2 (FCFS)");

  for (int i = 0; i < 3; i++)
    wait(0);

  printf("\n=== MLFQ Test Complete ===\n");
  exit(0);
}
