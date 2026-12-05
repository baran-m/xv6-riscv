#ifndef _PINFO_H_
#define _PINFO_H_

struct pinfo {
  int pid;           // Process ID
  int ppid;          // Parent process ID (0 for init)
  int state;         // Process state (UNUSED=0, USED=1, SLEEPING=2, RUNNABLE=3, RUNNING=4, ZOMBIE=5)
  uint64 sz;         // Size of process memory (bytes)
  char name[16];     // Process name

  // --- MLFQ fields ---
  int queue_level;    // Queue level (0=RR, 1=SJF, 2=FCFS)
  int wait_ticks;     // Wait ticks (for aging)
  int burst_time;     // Estimated burst time
  int confidence;     // Confidence level (0 to 100)

  // --- CFS fields ---
  int nice;           // Nice value (-20 to 19)
  uint64 vruntime;    // Virtual runtime
};

#endif // _PINFO_H_
