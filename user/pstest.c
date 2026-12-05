#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/pinfo.h"
#include "user/user.h"

static char*
st_name(int state)
{
  switch(state){
    case 2: return "SLEEPING";
    case 3: return "RUNNABLE";
    case 4: return "RUNNING ";
    case 5: return "ZOMBIE  ";
    default: return "OTHER   ";
  }
}

int
main(int argc, char *argv[])
{
  int pid1, pid2, pid3;
  static struct pinfo infos[64];

  printf("=== pstest: Testing getprocs syscall ===\n");
  printf("Parent PID = %d\n", getpid());

  // Children 1 and 2: in SLEEPING state
  pid1 = fork();
  if(pid1 == 0){
    pause(80);
    exit(0);
  }

  pid2 = fork();
  if(pid2 == 0){
    pause(80);
    exit(0);
  }

  // Child 3: performing CPU-bound computation (RUNNABLE / RUNNING)
  pid3 = fork();
  if(pid3 == 0){
    volatile int x = 0;
    int t0 = uptime();
    while(uptime() - t0 < 50){
      for(int k = 0; k < 10000; k++)
        x++;
    }
    exit(0);
  }

  // Wait briefly so all child processes start
  pause(5);

  // Test 1: max greater than process count (max = 64)
  printf("\n--- Test 1: max=64 (greater than process count) ---\n");
  int n_all = getprocs(infos, 64);
  printf("Returned count: %d (child pids: %d, %d, %d)\n", n_all, pid1, pid2, pid3);
  printf("PID\tPPID\tSTATE\t\tSIZE\tNAME\n");
  for(int i = 0; i < n_all; i++){
    printf("%d\t%d\t%s\t%d\t%s\n",
           infos[i].pid, infos[i].ppid, st_name(infos[i].state),
           (int)infos[i].sz, infos[i].name);
  }

  // Test 2: max less than process count (max = 2)
  printf("\n--- Test 2: max=2 (less than process count) ---\n");
  int n_two = getprocs(infos, 2);
  printf("Returned count with max=2: %d (expected 2)\n", n_two);

  // Test 3: invalid arguments
  printf("\n--- Test 3: invalid arguments ---\n");
  int r_neg = getprocs(infos, -1);
  int r_null = getprocs((struct pinfo*)0, 10);
  printf("getprocs(infos, -1) = %d (expected -1)\n", r_neg);
  printf("getprocs(0, 10)     = %d (expected -1)\n", r_null);

  for(int i = 0; i < 3; i++)
    wait(0);

  if(n_all >= 5 && n_two == 2 && r_neg == -1 && r_null == -1)
    printf("\n=== pstest: PASSED ===\n");
  else
    printf("\n=== pstest: CHECK OUTPUT ===\n");

  exit(0);
}
