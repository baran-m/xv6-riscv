#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/pinfo.h"
#include "user/user.h"

#define DURATION  300
#define NCHILDREN 3

int
main(int argc, char *argv[])
{
  int nice_values[NCHILDREN] = {0, 5, 0};
  int pids[NCHILDREN];

  printf("=== CFS Scheduler Test ===\n");

  // Validation check for setnice
  int bad1 = setnice(-999, 0);
  int bad2 = setnice(getpid(), 25);
  printf("Validation check: bad_pid=%d, bad_nice=%d (expected -1, -1)\n",
         bad1, bad2);

  printf("Children nice values: 0, 5, 0 (weights: 1024, 335, 1024)\n");
  printf("Expected ratio (nice=0 / nice=5): ~3.06 in CFS, ~1.0 in RR\n\n");

  int start_time = uptime();

  for (int i = 0; i < NCHILDREN; i++) {
    pids[i] = fork();
    if (pids[i] == 0) {
      setnice(getpid(), nice_values[i]);

      int counter = 0;
      volatile int dummy = 0;
      while (1) {
        for (int k = 0; k < 1024; k++)
          dummy++;
        counter++;
        if (uptime() - start_time >= DURATION)
          break;
      }

      printf("Child %d (pid=%d, nice=%d): counter=%d\n",
             i, getpid(), nice_values[i], counter);
      exit(0);
    } else {
      setnice(pids[i], nice_values[i]);
    }
  }

  // Mid-run snapshot showing nice and vruntime
  pause(DURATION / 2);
  static struct pinfo infos[64];
  int n = getprocs(infos, 64);
  printf("\n--- Snapshot at half duration ---\n");
  printf("PID\tNAME\t\tNICE\tVRUNTIME\n");
  for (int i = 0; i < n; i++) {
    printf("%d\t%s\t\t%d\t%d\n",
           infos[i].pid, infos[i].name,
           infos[i].nice, (int)infos[i].vruntime);
  }
  printf("\n");

  for (int i = 0; i < NCHILDREN; i++)
    wait(0);

  printf("\n=== CFS Test Complete ===\n");
  exit(0);
}
