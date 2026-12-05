#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/pinfo.h"
#include "user/user.h"

// Convert state number to a fixed-width string for aligned columns
char*
state_str(int state)
{
  // Order of enum procstate in kernel/proc.h:
  // UNUSED=0, USED=1, SLEEPING=2, RUNNABLE=3, RUNNING=4, ZOMBIE=5
  switch(state){
    case 0: return "UNUSED  ";
    case 1: return "USED    ";
    case 2: return "SLEEPING";
    case 3: return "RUNNABLE";
    case 4: return "RUNNING ";
    case 5: return "ZOMBIE  ";
    default: return "UNKNOWN ";
  }
}

int
main(int argc, char *argv[])
{
  static struct pinfo infos[64];  // Maximum of 64 processes (NPROC)
  int n;

  n = getprocs(infos, 64);
  if(n < 0){
    printf("ps: getprocs failed\n");
    exit(1);
  }

#if defined(MLFQ)
  printf("PID\tPPID\tSTATE\t\tSIZE\tNAME\tQLVL\tWAIT\tBURST\tCONF\n");
#elif defined(CFS)
  printf("PID\tPPID\tSTATE\t\tSIZE\tNAME\tNICE\tVRUNTIME\n");
#else
  printf("PID\tPPID\tSTATE\t\tSIZE\tNAME\n");
#endif

  for(int i = 0; i < n; i++){
#if defined(MLFQ)
    printf("%d\t%d\t%s\t%d\t%s\t%d\t%d\t%d\t%d\n",
           infos[i].pid,
           infos[i].ppid,
           state_str(infos[i].state),
           (int)infos[i].sz,
           infos[i].name,
           infos[i].queue_level,
           infos[i].wait_ticks,
           infos[i].burst_time,
           infos[i].confidence);
#elif defined(CFS)
    printf("%d\t%d\t%s\t%d\t%s\t%d\t%d\n",
           infos[i].pid,
           infos[i].ppid,
           state_str(infos[i].state),
           (int)infos[i].sz,
           infos[i].name,
           infos[i].nice,
           (int)infos[i].vruntime);
#else
    printf("%d\t%d\t%s\t%d\t%s\n",
           infos[i].pid,
           infos[i].ppid,
           state_str(infos[i].state),
           (int)infos[i].sz,
           infos[i].name);
#endif
  }

  exit(0);
}
