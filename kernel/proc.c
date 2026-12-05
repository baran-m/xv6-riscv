#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "pinfo.h"
#include "defs.h"

extern uint ticks;

struct cpu cpus[NCPU];

struct proc proc[NPROC];

struct proc *initproc;

int nextpid = 1;
struct spinlock pid_lock;

extern void forkret(void);
static void freeproc(struct proc *p);

extern char trampoline[]; // trampoline.S

// helps ensure that wakeups of wait()ing
// parents are not lost. helps obey the
// memory model when using p->parent.
// must be acquired before any p->lock.
struct spinlock wait_lock;

// Allocate a page for each process's kernel stack.
// Map it high in memory, followed by an invalid
// guard page.


static int nice_to_weight[40] = {
  /* nice -20..-16 */ 88761, 71755, 56483, 46273, 36291,
  /* nice -15..-11 */ 29154, 23254, 18705, 14949, 11916,
  /* nice -10.. -6 */  9548,  7620,  6100,  4904,  3906,
  /* nice  -5.. -1 */  3121,  2501,  1991,  1586,  1277,
  /* nice   0..  4 */  1024,   820,   655,   526,   423,
  /* nice   5..  9 */   335,   272,   215,   172,   137,
  /* nice  10.. 14 */   110,    87,    70,    56,    45,
  /* nice  15.. 19 */    36,    29,    23,    18,    15,
};

static int
get_weight(int nice)
{
  int idx = nice + 20;
  if (idx < 0) idx = 0;
  if (idx > 39) idx = 39;
  return nice_to_weight[idx];
}

#if defined(CFS)
static uint64
calc_min_vruntime(void)
{
  struct proc *q;
  uint64 minvr = 0;
  int found = 0;

  for (q = proc; q < &proc[NPROC]; q++) {
    int already_held = holding(&q->lock);
    if (!already_held)
      acquire(&q->lock);
    if (q->state == RUNNABLE || q->state == RUNNING) {
      if (!found || q->vruntime < minvr) {
        minvr = q->vruntime;
        found = 1;
      }
    }
    if (!already_held)
      release(&q->lock);
  }
  return found ? minvr : 0;
}
#endif


void
proc_mapstacks(pagetable_t kpgtbl)
{
  struct proc *p;

  for (p = proc; p < &proc[NPROC]; p++) {
    char *pa = kalloc();
    if (pa == 0)
      panic("kalloc");
    uint64 va = KSTACK((int)(p - proc));
    kvmmap(kpgtbl, va, (uint64)pa, PGSIZE, PTE_R | PTE_W);
  }
}

// initialize the proc table.
void
procinit(void)
{
  struct proc *p;

  initlock(&pid_lock, "nextpid");
  initlock(&wait_lock, "wait_lock");
  randinit();
  for (p = proc; p < &proc[NPROC]; p++) {
    initlock(&p->lock, "proc");
    p->state = UNUSED;
    p->kstack = KSTACK((int)(p - proc));
  }
}

// Must be called with interrupts disabled,
// to prevent race with process being moved
// to a different CPU.
int
cpuid()
{
  int id = r_tp();
  return id;
}

// Return this CPU's cpu struct.
// Interrupts must be disabled.
struct cpu *
mycpu(void)
{
  int id = cpuid();
  struct cpu *c = &cpus[id];
  return c;
}

// Return the current struct proc *, or zero if none.
struct proc *
myproc(void)
{
  push_off();
  struct cpu *c = mycpu();
  struct proc *p = c->proc;
  pop_off();
  return p;
}

int
allocpid()
{
  int pid;

  acquire(&pid_lock);
  pid = nextpid;
  nextpid = nextpid + 1;
  release(&pid_lock);

  return pid;
}

// Look in the process table for an UNUSED proc.
// If found, initialize state required to run in the kernel,
// and return with p->lock held.
// If there are no free procs, or a memory allocation fails, return 0.
static struct proc *
allocproc(void)
{
  struct proc *p;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state == UNUSED) {
      goto found;
    } else {
      release(&p->lock);
    }
  }
  return 0;

found:
  p->pid = allocpid();
  p->state = USED;

  // Allocate a trapframe page.
  if ((p->trapframe = (struct trapframe *)kalloc()) == 0) {
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // An empty user page table.
  p->pagetable = proc_pagetable(p);
  if (p->pagetable == 0) {
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // Set up new context to start executing at forkret,
  // which returns to user space.
  memset(&p->context, 0, sizeof(p->context));
  p->context.ra = (uint64)forkret;
  p->context.sp = p->kstack + PGSIZE;

  // Initialize MLFQ fields
  p->queue_level = 2;
  p->wait_ticks = 0;
  p->burst_time = 2;
  p->confidence = 50;
  p->quantum_ticks = 0;
  p->queue_enter = ticks;
  
  // Initialize CFS fields
  p->nice = 0;
  p->weight = get_weight(0);
  p->vruntime = 0;
  p->cfs_ticks = 0;
  p->cfs_slice = 0;

  return p;
}

// free a proc structure and the data hanging from it,
// including user pages.
// p->lock must be held.
static void
freeproc(struct proc *p)
{
  if (p->trapframe)
    kfree((void *)p->trapframe);
  p->trapframe = 0;
  if (p->pagetable)
    proc_freepagetable(p->pagetable, p->sz);
  p->pagetable = 0;
  p->sz = 0;
  p->pid = 0;
  p->name[0] = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  p->state = UNUSED;
}

// Create a user page table for a given process, with no user memory,
// but with trampoline and trapframe pages.
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // An empty page table.
  pagetable = uvmcreate();
  if (pagetable == 0)
    return 0;

  // map the trampoline code (for system call return)
  // at the highest user virtual address.
  // only the supervisor uses it, on the way
  // to/from user space, so not PTE_U.
  if (mappages(pagetable, TRAMPOLINE, PGSIZE, (uint64)trampoline,
               PTE_R | PTE_X) < 0) {
    uvmfree(pagetable, 0);
    return 0;
  }

  // map the trapframe page just below the trampoline page, for
  // trampoline.S.
  if (mappages(pagetable, TRAPFRAME, PGSIZE, (uint64)(p->trapframe),
               PTE_R | PTE_W) < 0) {
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

// Free a process's page table, and free the
// physical memory it refers to.
void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmfree(pagetable, sz);
}

// Set up first user process.
void
userinit(void)
{
  struct proc *p;

  p = allocproc();
  p->queue_level = 0; // init starts in queue 0 (RR)
  initproc = p;

  p->cwd = namei("/");

  p->state = RUNNABLE;

  release(&p->lock);
}

// Grow or shrink user memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint64 sz;
  struct proc *p = myproc();

  sz = p->sz;
  if (n > 0) {
    if (sz + n > TRAPFRAME) {
      return -1;
    }
    if ((sz = uvmalloc(p->pagetable, sz, sz + n, PTE_W)) == 0) {
      return -1;
    }
  } else if (n < 0) {
    sz = uvmdealloc(p->pagetable, sz, sz + n);
  }
  p->sz = sz;
  return 0;
}

// Create a new process, copying the parent.
// Sets up child kernel stack to return as if from fork() system call.
int
kfork(void)
{
  int i, pid;
  struct proc *np;
  struct proc *p = myproc();

  // Allocate process.
  if ((np = allocproc()) == 0) {
    return -1;
  }

  // Copy user memory from parent to child.
  if (uvmcopy(p->pagetable, np->pagetable, p->sz) < 0) {
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->sz = p->sz;

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;

  // increment reference counts on open file descriptors.
  for (i = 0; i < NOFILE; i++)
    if (p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  np->cwd = idup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));

  pid = np->pid;

  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);

#if defined(CFS)
  uint64 mvr = calc_min_vruntime();
#endif

  acquire(&np->lock);
  // Direct child of init (shell) starts in queue 0; others in queue 2
  np->queue_level = (p->pid == 1) ? 0 : 2;
  np->wait_ticks = 0;
  np->burst_time = 2;
  np->confidence = 50;
  np->quantum_ticks = 0;
  np->queue_enter = ticks;

  np->nice = 0;
  np->weight = get_weight(0);
#if defined(CFS)
  np->vruntime = mvr;
#else
  np->vruntime = 0;
#endif
  np->cfs_ticks = 0;
  np->cfs_slice = 0;

  np->state = RUNNABLE;
  release(&np->lock);

  return pid;
}

// Pass p's abandoned children to init.
// Caller must hold wait_lock.
void
reparent(struct proc *p)
{
  struct proc *pp;

  for (pp = proc; pp < &proc[NPROC]; pp++) {
    if (pp->parent == p) {
      pp->parent = initproc;
      wakeup(initproc);
    }
  }
}

// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait().
void
kexit(int status)
{
  struct proc *p = myproc();

  if (p == initproc)
    panic("init exiting");

  // Close all open files.
  for (int fd = 0; fd < NOFILE; fd++) {
    if (p->ofile[fd]) {
      struct file *f = p->ofile[fd];
      fileclose(f);
      p->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(p->cwd);
  end_op();
  p->cwd = 0;

  acquire(&wait_lock);

  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  wakeup(p->parent);

  acquire(&p->lock);

  p->xstate = status;
  p->state = ZOMBIE;

  release(&wait_lock);

  // Jump into the scheduler, never to return.
  sched();
  panic("zombie exit");
}

// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.
int
kwait(uint64 addr)
{
  struct proc *pp;
  int havekids, pid;
  struct proc *p = myproc();

  acquire(&wait_lock);

  for (;;) {
    // Scan through table looking for exited children.
    havekids = 0;
    for (pp = proc; pp < &proc[NPROC]; pp++) {
      if (pp->parent == p) {
        // make sure the child isn't still in exit() or swtch().
        acquire(&pp->lock);

        havekids = 1;
        if (pp->state == ZOMBIE) {
          // Found one.
          pid = pp->pid;
          if (addr != 0 &&
              copyout(p->pagetable, p->sz, addr, (char *)&pp->xstate,
                      sizeof(pp->xstate)) < 0) {
            release(&pp->lock);
            release(&wait_lock);
            return -1;
          }
          pp->parent = 0;
          freeproc(pp);
          release(&pp->lock);
          release(&wait_lock);
          return pid;
        }
        release(&pp->lock);
      }
    }

    // No point waiting if we don't have any children.
    if (!havekids || killed(p)) {
      release(&wait_lock);
      return -1;
    }

    // Wait for a child to exit.
    sleep_prepare(p); //DOC: wait-sleep
    release(&wait_lock);
    sleep();
    acquire(&wait_lock);
  }
}

// Per-CPU process scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();

  c->proc = 0;
  for (;;) {
    // The most recent process to run may have had interrupts
    // turned off; enable them to avoid a deadlock if all
    // processes are waiting. Then turn them back off
    // to avoid a possible race between an interrupt
    // and wfi.
    intr_on();
    intr_off();

#if defined(MLFQ)
    /* =========== MLFQ Scheduler =========== */
    struct proc *chosen = 0;

    // --- Queue 0: Round Robin (highest priority) ---
    {
      static int last_rr = -1;
      int start = (last_rr + 1) % NPROC;
      for (int i = 0; i < NPROC; i++) {
        int idx = (start + i) % NPROC;
        p = &proc[idx];
        acquire(&p->lock);
        if (p->state == RUNNABLE && p->queue_level == 0) {
          chosen = p;
          last_rr = idx;
          break; // chosen->lock remains held
        }
        release(&p->lock);
      }
    }

    // --- Queue 1: Approximate SJF with Confidence ---
    if (!chosen) {
      struct {
        struct proc *p;
        int burst;
        int pid;
      } sjf[NPROC];
      int sjf_count = 0;

      for (p = proc; p < &proc[NPROC]; p++) {
        acquire(&p->lock);
        if (p->state == RUNNABLE && p->queue_level == 1) {
          sjf[sjf_count].p = p;
          sjf[sjf_count].burst = p->burst_time;
          sjf[sjf_count].pid = p->pid;
          sjf_count++;
        }
        release(&p->lock);
      }

      // Sort ascending by burst_time (tie-break by smaller PID)
      for (int i = 0; i < sjf_count - 1; i++) {
        for (int j = 0; j < sjf_count - i - 1; j++) {
          if (sjf[j].burst > sjf[j+1].burst ||
              (sjf[j].burst == sjf[j+1].burst && sjf[j].pid > sjf[j+1].pid)) {
            struct proc *tp = sjf[j].p;
            int tb = sjf[j].burst;
            int tpid = sjf[j].pid;
            sjf[j] = sjf[j+1];
            sjf[j+1].p = tp;
            sjf[j+1].burst = tb;
            sjf[j+1].pid = tpid;
          }
        }
      }

      // Pick first process passing confidence check (or last one unconditionally)
      for (int i = 0; i < sjf_count; i++) {
        p = sjf[i].p;
        acquire(&p->lock);
        if (p->state != RUNNABLE || p->queue_level != 1) {
          release(&p->lock);
          continue;
        }
        if (i == sjf_count - 1 || rand_range(100) <= p->confidence) {
          chosen = p;
          break; // chosen->lock remains held
        }
        release(&p->lock);
      }

      // Multi-core fallback if last candidate was taken by another CPU
      if (!chosen && sjf_count > 0) {
        for (int i = 0; i < sjf_count; i++) {
          p = sjf[i].p;
          acquire(&p->lock);
          if (p->state == RUNNABLE && p->queue_level == 1) {
            chosen = p;
            break;
          }
          release(&p->lock);
        }
      }
    }

    // --- Queue 2: FCFS (lowest priority) ---
    if (!chosen) {
      uint64 earliest = 0;
      for (p = proc; p < &proc[NPROC]; p++) {
        acquire(&p->lock);
        if (p->state == RUNNABLE && p->queue_level == 2) {
          if (!chosen || p->queue_enter < earliest ||
              (p->queue_enter == earliest && p->pid < chosen->pid)) {
            if (chosen)
              release(&chosen->lock);
            chosen = p;
            earliest = p->queue_enter;
            continue; // chosen->lock remains held
          }
        }
        release(&p->lock);
      }
    }

    if (chosen) {
      chosen->state = RUNNING;
      chosen->wait_ticks = 0;
      chosen->quantum_ticks = 0;
      c->proc = chosen;
      swtch(&c->context, &chosen->context);

      // Don't re-enable interrupts on release.
      mycpu()->intena = 0;

      c->proc = 0;
      release(&chosen->lock);
    } else {
      asm volatile("wfi");
    }

#elif defined(CFS)
    /* =========== CFS Scheduler =========== */
    struct proc *chosen = 0;
    uint64 min_vrt = 0;
    int tw = 0;

    for (p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if (p->state == RUNNABLE || p->state == RUNNING) {
        tw += p->weight;
      }
      if (p->state == RUNNABLE) {
        // Smallest vruntime; tie-break by smaller PID for determinism
        if (!chosen || p->vruntime < min_vrt ||
            (p->vruntime == min_vrt && p->pid < chosen->pid)) {
          if (chosen)
            release(&chosen->lock);
          chosen = p;
          min_vrt = p->vruntime;
          continue; // chosen->lock remains held
        }
      }
      release(&p->lock);
    }

    if (chosen) {
      if (tw <= 0)
        tw = (chosen->weight > 0) ? chosen->weight : 1024;
      int slice = (CFS_PERIOD * chosen->weight) / tw;
      if (slice < CFS_MIN_GRAN)
        slice = CFS_MIN_GRAN;

      chosen->state = RUNNING;
      chosen->cfs_ticks = 0;
      chosen->cfs_slice = slice;
      c->proc = chosen;
      swtch(&c->context, &chosen->context);

      // Don't re-enable interrupts on release.
      mycpu()->intena = 0;

      c->proc = 0;
      release(&chosen->lock);
    } else {
      asm volatile("wfi");
    }

#else
    /* =========== Round Robin (default) =========== */
    int found = 0;
    for (p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if (p->state == RUNNABLE) {
        p->state = RUNNING;
        c->proc = p;
        swtch(&c->context, &p->context);

        // Don't re-enable interrupts on release.
        mycpu()->intena = 0;

        c->proc = 0;
        found = 1;
      }
      release(&p->lock);
    }
    if (found == 0) {
      // nothing to run; stop running on this core until an interrupt.
      asm volatile("wfi");
    }
#endif
  }
}

// Switch to scheduler.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if (!holding(&p->lock))
    panic("sched p->lock");
  if (mycpu()->noff != 1)
    panic("sched locks");
  if (p->state == RUNNING)
    panic("sched RUNNING");
  if (intr_get())
    panic("sched interruptible");

  intena = mycpu()->intena;
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
  p->state = RUNNABLE;
  p->wait_ticks = 0;
  p->queue_enter = ticks;
  sched();
  release(&p->lock);
}

// A fork child's very first scheduling by scheduler()
// will swtch to forkret.
void
forkret(void)
{
  extern char userret[];
  static int first = 1;
  struct proc *p = myproc();

  // Still holding p->lock from scheduler.
  release(&p->lock);

  if (first) {
    first = 0;

    // File system initialization must be run in the context of a
    // regular process (e.g., because it calls sleep), and thus cannot
    // be run from main().
    fsinit(ROOTDEV);

    // We can invoke kexec() now that file system is initialized.
    // Put the return value (argc) of kexec into a0.
    p->trapframe->a0 = kexec("/init", (char *[]){"/init", 0});
    if (p->trapframe->a0 == -1) {
      panic("exec");
    }
  }

  // return to user space, mimicing usertrap()'s return.
  prepare_return();
  uint64 satp = MAKE_SATP(p->pagetable);
  uint64 trampoline_userret = TRAMPOLINE + (userret - trampoline);
  ((void (*)(uint64))trampoline_userret)(satp);
}

// Register current process as waiting for wakeups on chan.
void
sleep_prepare(void *chan)
{
  struct proc *p = myproc();

  acquire(&p->lock);
  if (chan == 0)
    panic("sleep_prepare: zero chan");
  p->chan = chan;
  release(&p->lock);
}

// Put the thread to sleep.
void
sleep(void)
{
  struct proc *p = myproc();

  acquire(&p->lock);
  if (p->chan != 0) {
    p->state = SLEEPING;
    sched();
  }
  release(&p->lock);
}

// Wake up all processes sleeping on channel chan.
void
wakeup(void *chan)
{
  struct proc *p;
#if defined(CFS)
  uint64 mvr = calc_min_vruntime();
#endif

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->chan == chan) {
      p->chan = 0;
      if (p->state == SLEEPING) {
        p->state = RUNNABLE;
        p->wait_ticks = 0;
        p->queue_enter = ticks;
#if defined(CFS)
        if (p->vruntime < mvr)
          p->vruntime = mvr;
#endif
      }
    }
    release(&p->lock);
  }
}

// Kill the process with the given pid.
int
kkill(int pid)
{
  struct proc *p;

  if (pid == 0)
    return -1;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->pid == pid) {
      p->killed = 1;
      if (p->state == SLEEPING) {
        p->state = RUNNABLE;
        p->wait_ticks = 0;
        p->queue_enter = ticks;
      }
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

void
setkilled(struct proc *p)
{
  acquire(&p->lock);
  p->killed = 1;
  release(&p->lock);
}

int
killed(struct proc *p)
{
  int k;

  acquire(&p->lock);
  k = p->killed;
  release(&p->lock);
  return k;
}

// Copy to either a user address, or kernel address.
int
either_copyout(int user_dst, uint64 dst, void *src, uint64 len)
{
  struct proc *p = myproc();
  if (user_dst) {
    return copyout(p->pagetable, p->sz, dst, src, len);
  } else {
    memmove((char *)dst, src, len);
    return 0;
  }
}

// Copy from either a user address, or kernel address.
int
either_copyin(void *dst, int user_src, uint64 src, uint64 len)
{
  struct proc *p = myproc();
  if (user_src) {
    return copyin(p->pagetable, p->sz, dst, src, len);
  } else {
    memmove(dst, (char *)src, len);
    return 0;
  }
}

// Print a process listing to console (Ctrl+P).
void
procdump(void)
{
  static char *states[] = {
    // clang-format off
    [UNUSED]    = "unused",
    [USED]      = "used",
    [SLEEPING]  = "sleep ",
    [RUNNABLE]  = "runble",
    [RUNNING]   = "run   ",
    [ZOMBIE]    = "zombie"
    // clang-format on
  };
  struct proc *p;
  char *state;

printk("\n");
#if defined(MLFQ)
  printk("PID\tSTATE\tNAME\tQLVL\tWAIT\tBURST\tCONF\n");
#elif defined(CFS)
  printk("PID\tSTATE\tNAME\tNICE\tVRUNTIME\n");
#endif
  for (p = proc; p < &proc[NPROC]; p++) {
    if (p->state == UNUSED)
      continue;
    if (p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";

#if defined(MLFQ)
    printk("%d\t%s\t%s\t%d\t%d\t%d\t%d\n",
           p->pid, state, p->name,
           p->queue_level, p->wait_ticks,
           p->burst_time, p->confidence);
#elif defined(CFS)
    printk("%d\t%s\t%s\t%d\t%d\n",
           p->pid, state, p->name,
           p->nice, (int)p->vruntime);
#else
    printk("%d %s %s\n", p->pid, state, p->name);
#endif
  }
}
// Copy information about active processes into the user buffer at buf_addr.
int
getprocs(uint64 buf_addr, int max)
{
  struct proc *p;
  struct proc *curproc = myproc();
  struct pinfo info;
  int count = 0;

  if (max <= 0 || buf_addr == 0)
    return -1;

  for (p = proc; p < &proc[NPROC] && count < max; p++) {
    acquire(&wait_lock);
    acquire(&p->lock);

    if (p->state == UNUSED) {
      release(&p->lock);
      release(&wait_lock);
      continue;
    }

    memset(&info, 0, sizeof(info));

    info.pid = p->pid;
    info.ppid = p->parent ? p->parent->pid : 0;
    info.state = p->state;
    info.sz = p->sz;
    safestrcpy(info.name, p->name, sizeof(info.name));

    // MLFQ fields
    info.queue_level = p->queue_level;
    info.wait_ticks = p->wait_ticks;
    info.burst_time = p->burst_time;
    info.confidence = p->confidence;
    // CFS fields
    info.nice = p->nice;
    info.vruntime = p->vruntime;

    release(&p->lock);
    release(&wait_lock);

    if (copyout(curproc->pagetable, curproc->sz,
                buf_addr + count * sizeof(info),
                (char *)&info, sizeof(info)) < 0) {
      return -1;
    }

    count++;
  }

  return count;
}

// Set burst_time and confidence for a process (helper syscall for MLFQ tests)
int
setburst(int pid, int bt, int conf)
{
  if (bt <= 0 || conf < 0 || conf > 100)
    return -1;

  struct proc *p;
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state != UNUSED && p->pid == pid) {
      p->burst_time = bt;
      p->confidence = conf;
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

int
setnice(int pid, int nice)
{
  if (nice < -20 || nice > 19)
    return -1;

  struct proc *p;
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state != UNUSED && p->pid == pid) {
      p->nice = nice;
      p->weight = get_weight(nice);
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

// Increment wait_ticks for RUNNABLE processes and promote on starvation
// (called once per clock tick from clockintr on CPU 0)
void
mlfq_aging(void)
{
#if defined(MLFQ)
  struct proc *p;
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state == RUNNABLE) {
      p->wait_ticks++;
      if (p->wait_ticks >= AGING_THRESHOLD && p->queue_level > 0) {
        p->queue_level--;
        p->wait_ticks = 0;
        p->queue_enter = ticks;
      }
    }
    release(&p->lock);
  }
#endif
}

// Per-CPU timer tick handler for the currently running process
void
sched_tick(void)
{
#if defined(MLFQ)
  struct proc *cur = myproc();
  if (cur == 0)
    return;

  acquire(&cur->lock);
  if (cur->state != RUNNING) {
    release(&cur->lock);
    return;
  }

  cur->quantum_ticks++;
  int should_yield = 0;

  if (cur->queue_level == 0) {
    // Queue 0 (RR): preempt after RR_QUANTUM ticks
    // printk("[RR] pid=%d tick=%d\n", cur->pid, cur->quantum_ticks);
    if (cur->quantum_ticks >= RR_QUANTUM) {
      should_yield = 1;
      cur->quantum_ticks = 0;
    }
  } else if (cur->queue_level == 1) {
    // Queue 1 (SJF): re-evaluate after burst_time ticks
    if (cur->quantum_ticks >= cur->burst_time) {
      should_yield = 1;
      cur->quantum_ticks = 0;
    }
  }
  // Queue 2 (FCFS): non-preemptive on clock tick

  release(&cur->lock);
  if (should_yield)
    yield();

#elif defined(CFS)
  struct proc *cur = myproc();
  if (cur == 0)
    return;

  acquire(&cur->lock);
  if (cur->state != RUNNING) {
    release(&cur->lock);
    return;
  }

  cur->cfs_ticks++;
  uint64 w = (cur->weight > 0) ? (uint64)cur->weight : 1024;
  uint64 delta = (1ULL * 1024 * CFS_SCALE) / w;
  cur->vruntime += delta;

  int should_yield = (cur->cfs_ticks >= cur->cfs_slice);
  release(&cur->lock);

  if (should_yield)
    yield();

#else
  // Default xv6 Round Robin: yield on every clock tick
  struct proc *cur = myproc();
  if (cur != 0 && cur->state == RUNNING)
    yield();
#endif
}
