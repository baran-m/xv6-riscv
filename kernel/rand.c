#include "types.h"
#include "param.h"
#include "riscv.h"
#include "spinlock.h"
#include "defs.h"

static struct spinlock rand_lock;
static unsigned long rand_seed = 123456789UL;

#define LCG_A 1103515245UL
#define LCG_C 12345UL
#define LCG_M 2147483648UL  // 2^31

void
randinit(void)
{
  initlock(&rand_lock, "rand");
}

unsigned long
lcg_rand(void)
{
  unsigned long val;
  acquire(&rand_lock);
  rand_seed = (LCG_A * rand_seed + LCG_C) % LCG_M;
  val = rand_seed;
  release(&rand_lock);
  return val;
}

int
rand_range(int max)
{
  if (max <= 0)
    return 0;
  return (int)((lcg_rand() >> 16) % (unsigned long)max);
}
