#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "pinfo.h"
#include "defs.h"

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
struct spinlock wait_lock;

extern uint ticks;

static struct spinlock lcg_lock;

#ifdef SCHED_MLFQ
static uint64 lcg_seed = 123456789ULL;
static int rr_last = 0;

static uint
lcg_rand(void)
{
  uint r;
  acquire(&lcg_lock);
  lcg_seed = (1664525ULL * lcg_seed + 1013904223ULL) & 0xFFFFFFFFULL;
  r = (uint)((lcg_seed >> 16) & 0x7FFF);
  release(&lcg_lock);
  return r;
}
#endif

static const int prio_to_weight[40] = {
 /* -20 */ 88761, 71755, 56483, 46273, 36291,
 /* -15 */ 29154, 23254, 18705, 14949, 11916,
 /* -10 */  9548,  7620,  6100,  4904,  3906,
 /*  -5 */  3121,  2501,  1991,  1586,  1277,
 /*   0 */  1024,   820,   655,   526,   423,
 /*   5 */   335,   272,   215,   172,   137,
 /*  10 */   110,    87,    70,    56,    45,
 /*  15 */    36,    29,    23,    18,    15,
};

#ifdef SCHED_CFS
static uint64
cfs_min_vruntime(void)
{
  struct proc *p;
  uint64 min_vr = 0;
  int has_any = 0;

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == RUNNABLE || p->state == RUNNING) {
      if(!has_any || p->vruntime < min_vr) {
        min_vr = p->vruntime;
        has_any = 1;
      }
    }
    release(&p->lock);
  }
  return min_vr;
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
  initlock(&lcg_lock, "lcg");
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
  p->queue = 3;
  p->wait_ticks = 0;
  p->burst_time = 2;
  p->confidence = 50;
  p->quantum_ticks = 0;
  p->queue_enter_tick = ticks;
  p->nice = 0;
  p->weight = prio_to_weight[20];
  p->vruntime = 0;
  p->cfs_ticks = 0;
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
  initproc = p;

  p->cwd = namei("/");

  p->queue = 1;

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

  #ifdef SCHED_CFS
  uint64 min_vr = cfs_min_vruntime();
#endif
  acquire(&np->lock);
#ifdef SCHED_CFS
  np->vruntime = min_vr;
#endif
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

// Per-C process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run.
//  - swtch to start running that process.
//  - eventually that process transfers control
//    via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();

  c->proc = 0;
  for(;;){
    intr_on();
    intr_off();

    int found = 0;
#ifdef SCHED_MLFQ
    struct proc *selected = 0;

    // 1. Queue 1: Round Robin (resume from rr_last)
    int start = rr_last;
    for(int i = 1; i <= NPROC; i++) {
      int idx = (start + i) % NPROC;
      p = &proc[idx];
      acquire(&p->lock);
      if(p->state == RUNNABLE && p->queue == 1) {
        selected = p;
        rr_last = idx;
        break;
      }
      release(&p->lock);
    }

    // 2. Queue 2: Approximate SJF using LCG
    if(selected == 0) {
      int cidx[NPROC], cburst[NPROC], cconf[NPROC];
      int ncand = 0;

      for(int i = 0; i < NPROC; i++) {
        p = &proc[i];
        acquire(&p->lock);
        if(p->state == RUNNABLE && p->queue == 2) {
          cidx[ncand] = i;
          cburst[ncand] = p->burst_time;
          cconf[ncand] = p->confidence;
          ncand++;
        }
        release(&p->lock);
      }

      // Sort candidates by burst_time ascending
      for(int i = 1; i < ncand; i++) {
        int ti = cidx[i], tb = cburst[i], tc = cconf[i];
        int j = i - 1;
        while(j >= 0 && cburst[j] > tb) {
          cidx[j + 1] = cidx[j];
          cburst[j + 1] = cburst[j];
          cconf[j + 1] = cconf[j];
          j--;
        }
        cidx[j + 1] = ti;
        cburst[j + 1] = tb;
        cconf[j + 1] = tc;
      }

      for(int i = 0; i < ncand; i++) {
        int r = lcg_rand() % 100;
        if(i == ncand - 1 || r <= cconf[i]) {
          p = &proc[cidx[i]];
          acquire(&p->lock);
          if(p->state == RUNNABLE && p->queue == 2) {
            selected = p;
            break;
          }
          release(&p->lock);
        }
      }

      // Multicore fallback if last candidate was picked by another CPU
      if(selected == 0 && ncand > 0) {
        for(int i = 0; i < ncand; i++) {
          p = &proc[cidx[i]];
          acquire(&p->lock);
          if(p->state == RUNNABLE && p->queue == 2) {
            selected = p;
            break;
          }
          release(&p->lock);
        }
      }
    }

    // 3. Queue 3: FCFS (earliest queue_enter_tick)
    if(selected == 0) {
      int best_idx = -1;
      uint best_tick = 0;
      int best_pid = 0;

      for(int i = 0; i < NPROC; i++) {
        p = &proc[i];
        acquire(&p->lock);
        if(p->state == RUNNABLE && p->queue == 3) {
          if(best_idx == -1 ||
             p->queue_enter_tick < best_tick ||
             (p->queue_enter_tick == best_tick && p->pid < best_pid)) {
            best_idx = i;
            best_tick = p->queue_enter_tick;
            best_pid = p->pid;
          }
        }
        release(&p->lock);
      }

      if(best_idx != -1) {
        p = &proc[best_idx];
        acquire(&p->lock);
        if(p->state == RUNNABLE && p->queue == 3) {
          selected = p;
        } else {
          release(&p->lock);
        }
      }
    }

    if(selected != 0) {
      selected->state = RUNNING;
      selected->wait_ticks = 0;
      selected->quantum_ticks = 0;
      c->proc = selected;
      swtch(&c->context, &selected->context);
      c->proc = 0;
      release(&selected->lock);
      found = 1;
    }
#elif defined(SCHED_CFS)
    int best_idx = -1;
    uint64 best_vr = 0;
    int best_pid = 0;

    for(int i = 0; i < NPROC; i++) {
      p = &proc[i];
      acquire(&p->lock);
      if(p->state == RUNNABLE) {
        if(best_idx == -1 ||
           p->vruntime < best_vr ||
           (p->vruntime == best_vr && p->pid < best_pid)) {
          best_idx = i;
          best_vr = p->vruntime;
          best_pid = p->pid;
        }
      }
      release(&p->lock);
    }

    if(best_idx != -1) {
      p = &proc[best_idx];
      acquire(&p->lock);
      if(p->state == RUNNABLE) {
        p->state = RUNNING;
        p->cfs_ticks = 0;
        c->proc = p;
        swtch(&c->context, &p->context);
        c->proc = 0;
      }
      release(&p->lock);
      found = 1;
    }
#else
    for(p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if(p->state == RUNNABLE) {
        p->state = RUNNING;
        c->proc = p;
        swtch(&c->context, &p->context);
        c->proc = 0;
        found = 1;
      }
      release(&p->lock);
    }
#endif
    if(found == 0) {
      asm volatile("wfi");
    }
  }
}

// Switch to scheduler.  Must hold only p->lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->noff, but that would
// break in the few places where a lock is held but
// there's no process.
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
  p->quantum_ticks = 0;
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

// Put the thread to sleep.  Assumes sleep_prepare() was called before.
// If the channel registered by sleep_prepare() has been woken up in
// the meantime, do not go to sleep, and instead return immediately.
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
#ifdef SCHED_CFS
  uint64 min_vr = cfs_min_vruntime();
#endif

  for(p = proc; p < &proc[NPROC]; p++) {
    if(p != myproc()){
      acquire(&p->lock);
      if(p->state == SLEEPING && p->chan == chan) {
        p->state = RUNNABLE;
        p->wait_ticks = 0;
        p->queue_enter_tick = ticks;
#ifdef SCHED_CFS
        if(p->vruntime < min_vr)
          p->vruntime = min_vr;
#endif
      }
      release(&p->lock);
    }
  }
}

// Kill the process with the given pid.
// The victim won't exit until it tries to return
// to user space (see usertrap() in trap.c).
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
        // Wake process from sleep().
        p->state = RUNNABLE;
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

// Copy to either a user address, or kernel address,
// depending on usr_dst.
// Returns 0 on success, -1 on error.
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

// Copy from either a user address, or kernel address,
// depending on usr_src.
// Returns 0 on success, -1 on error.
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

// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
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
  for (p = proc; p < &proc[NPROC]; p++) {
    if (p->state == UNUSED)
      continue;
    if (p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
#ifdef SCHED_CFS
    printk("%d %s %s nice=%d vruntime=%d", p->pid, state, p->name, p->nice, (int)p->vruntime);
#else
    printk("%d %s %s", p->pid, state, p->name);
#endif
    printk("\n");
  }
}
int
getprocs(uint64 addr, int max)
{
  struct proc *p;
  struct proc *cur = myproc();
  struct pinfo *kbuf;
  int count = 0;

  if(max < 0)
    return -1;
  if(max == 0)
    return 0;
  if(addr == 0)
    return -1;

  kbuf = (struct pinfo *)kalloc();
  if(kbuf == 0)
    return -1;

  acquire(&wait_lock);
  for(p = proc; p < &proc[NPROC] && count < max; p++) {
    acquire(&p->lock);
    if(p->state != UNUSED) {
      kbuf[count].pid = p->pid;
      kbuf[count].ppid = (p->parent != 0) ? p->parent->pid : 0;
      kbuf[count].state = p->state;
      kbuf[count].sz = p->sz;
      safestrcpy(kbuf[count].name, p->name, sizeof(kbuf[count].name));
      kbuf[count].queue = p->queue;
      kbuf[count].wait_ticks = p->wait_ticks;
      kbuf[count].burst_time = p->burst_time;
      kbuf[count].confidence = p->confidence;
      count++;
    }
    release(&p->lock);
  }
  release(&wait_lock);

  if(count > 0) {
    if(copyout(cur->pagetable, cur->sz, addr, (char *)kbuf, count * sizeof(struct pinfo)) < 0) {
      kfree(kbuf);
      return -1;
    }
  }

  kfree(kbuf);
  return count;
}
int
setsjf(int pid, int burst, int conf)
{
  struct proc *p;

  if(burst <= 0 || conf < 0 || conf > 100)
    return -1;

  if(pid == 0) {
    p = myproc();
    acquire(&p->lock);
    p->burst_time = burst;
    p->confidence = conf;
    release(&p->lock);
    return 0;
  }

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state != UNUSED && p->pid == pid) {
      p->burst_time = burst;
      p->confidence = conf;
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

static int
has_higher_prio_runnable(int cur_queue)
{
  struct proc *p;
  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == RUNNABLE && p->queue < cur_queue) {
      release(&p->lock);
      return 1;
    }
    release(&p->lock);
  }
  return 0;
}

void
mlfq_tick(uint cur_ticks)
{
  struct proc *p;
  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == RUNNABLE) {
      p->wait_ticks++;
      if(p->queue > 1 && p->wait_ticks >= AGING_THRESHOLD) {
        p->queue--;
        p->wait_ticks = 0;
        p->queue_enter_tick = cur_ticks;
      }
    }
    release(&p->lock);
  }
}

void
mlfq_clock_yield(void)
{
  struct proc *p = myproc();
  if(p == 0)
    return;

  acquire(&p->lock);
  if(p->state != RUNNING) {
    release(&p->lock);
    return;
  }
  p->quantum_ticks++;
  int q = p->queue;
  int qt = p->quantum_ticks;
  release(&p->lock);

  int need_yield = 0;
  if(q == 1) {
    if(qt >= RR_QUANTUM)
      need_yield = 1;
  } else if(q == 2) {
    if(has_higher_prio_runnable(2) || qt >= RR_QUANTUM)
      need_yield = 1;
  } else {
    // Queue 3 (FCFS): do not preempt for another Q3 process; yield only if Q1/Q2 is ready
    if(has_higher_prio_runnable(3))
      need_yield = 1;
  }

  if(need_yield)
    yield();
}

int
setnice(int pid, int nice)
{
  struct proc *p;

  if(pid <= 0 || nice < -20 || nice > 19)
    return -1;

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state != UNUSED && p->pid == pid) {
      p->nice = nice;
      p->weight = prio_to_weight[nice + 20];
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

void
cfs_clock_yield(void)
{
  struct proc *p = myproc();
  if(p == 0)
    return;

  uint64 total_weight = 0;
  struct proc *q;
  for(q = proc; q < &proc[NPROC]; q++) {
    acquire(&q->lock);
    if(q->state == RUNNABLE || q->state == RUNNING)
      total_weight += q->weight;
    release(&q->lock);
  }

  acquire(&p->lock);
  if(p->state != RUNNING) {
    release(&p->lock);
    return;
  }

  p->vruntime += (1024ULL * CFS_SCALE) / p->weight;
  p->cfs_ticks++;

  uint64 denom = total_weight > 0 ? total_weight : p->weight;
  uint64 slice = (CFS_PERIOD * (uint64)p->weight) / denom;
  if(slice < CFS_MIN_GRAN)
    slice = CFS_MIN_GRAN;

  int need_yield = (p->cfs_ticks >= (int)slice);
  release(&p->lock);

  if(need_yield)
    yield();
}
