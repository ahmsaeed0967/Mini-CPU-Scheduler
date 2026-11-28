========================================================================
OPERATING SYSTEMS LAB | FINAL PROJECT: MINI CPU SCHEDULER
========================================================================

1. GROUP MEMBERS & CONTRIBUTIONS
------------------------------------------------------------------------
- Member 1: Ahmed Saeed (Roll No: 24I-2005)
  Contribution: System architecture, live multithreaded execution engine
  (arrival thread, job threads, per-job run/done semaphores, state_mutex),
  and Round Robin / SRTF preemption logic.

- Member 2: Muhammad Adam (Roll No: 22I-1792)
  Contribution: Input file parser and validation, FCFS/SJF/SRTF/RR tie-
  breaking rules, Gantt chart generator, and metrics calculation.

- Member 3: Abdul Qadeer (Roll No: 24I-2027)
  Contribution: IPC subsystems — Logger process (fork + pipe + dup2),
  Shared-Memory Report process (fork + exec + POSIX shm_open/mmap +
  named semaphores), Makefile, and test workloads.


2. HOW TO COMPILE AND RUN
------------------------------------------------------------------------
Build all binaries (scheduler, logger, report) using a single command:
    make

Clean compiled binaries and logs:
    make clean

Run a single scheduling algorithm (also invokes the shared-memory report):
    ./scheduler inputs/jobs1.txt fcfs
    ./scheduler inputs/jobs1.txt sjf
    ./scheduler inputs/jobs1.txt srtf
    ./scheduler inputs/jobs1.txt rr 2

Run all algorithms + comparison table:
    ./scheduler inputs/jobs1.txt all 2

Run with optional Context-Switch Cost bonus (4th argument = cs_cost):
    ./scheduler inputs/jobs4_starvation.txt all 2 1

Optional plain-text mode (disable ANSI terminal colors):
    NO_COLOR=1 ./scheduler inputs/jobs1.txt rr 2


3. SYNCHRONISATION & IPC DESIGN
------------------------------------------------------------------------
A. Mutexes (within scheduler process):
   - state_mutex (pthread_mutex_t): Protects all shared scheduling state
     including the ready queue (ready_queue, rq_head, rq_tail, rq_size),
     job states (remaining, first_start, completion, in_queue, arrived,
     finished), simulation clock (current_time), slice_to_run, and
     stop_threads.

B. Unnamed Semaphores (within scheduler process):
   - jobs[i].run_sem (initial value = 0): One semaphore per job thread.
     Each job thread blocks on sem_wait(&jobs[i].run_sem) until the
     dispatcher grants it the CPU via sem_post(&jobs[i].run_sem).
   - done_sem (initial value = 0): Dispatcher blocks on sem_wait(&done_sem)
     while the active job thread executes its time unit; the job thread
     posts done_sem upon finishing its slice.
   - tick_req_sem & tick_ack_sem (initial value = 0): Synchronizes the
     dispatcher with arrival_thread_fn at every time-unit boundary so
     arrivals at time t are enqueued deterministically without busy-waiting.

C. Inter-Process Communication (IPC):
   - Logger Process (fork + pipe + dup2):
     The scheduler creates an unnamed pipe, forks a child, redirects the
     pipe's read end to STDIN_FILENO using dup2(), closes unused file
     descriptors in both parent and child, and execs ./logger. Events
     (arrived, started, resumed, preempted, finished) are streamed over
     the pipe and written to schedule.log. Closing the pipe write end at
     completion sends EOF to the logger, and waitpid() prevents zombies.
   - Shared-Memory Report Process (POSIX shm_open + mmap + fork + exec):
     We chose POSIX shared memory (/mini_cpu_sched_shm) paired with two
     named POSIX semaphores:
       * /mini_cpu_sched_rep_ready (initial value = 0): Posted by the
         scheduler only after writing final SharedReport metrics into
         shared memory; ./report waits on it before reading.
       * /mini_cpu_sched_rep_done (initial value = 0): Posted by ./report
         after printing the report so the scheduler safely unmaps, unlinks
         shared memory, unlinks both semaphores, and reaps the child.


4. CONVENTIONS, BONUSES & KNOWN LIMITATIONS
------------------------------------------------------------------------
- Time Unit: Defined as TIME_UNIT_US = 50000 (50 ms) in src/scheduler.c.
- Tie-Breaking: Earlier arrival time wins; if still tied, smaller job ID
  (numeric order when numbered, e.g., P2 < P10) wins.

- Round Robin Arrival Order: If a job arrives at the exact time unit a
  running job's quantum expires, the arrival thread enqueues the new job
  before the dispatcher re-queues the preempted job.

- SRTF Preemption: Checked at every 1 time-unit boundary. Preempts only
  when a ready job has strictly smaller remaining time; equal continues.

- Context Switch Counting: Incremented only when switching between two
  different non-idle jobs. First dispatch and IDLE transitions are excluded.

 BONUS Implementations:---
- Bonus 1 (Context-Switch Cost): Optional 4th CLI argument [cs_cost] adds
  fixed overhead per context switch and prints a Round Robin quantum
  sensitivity table (q=1, q=2, q=4) in 'all' mode.
- Bonus 2 (Starvation Demo): inputs/jobs4_starvation.txt demonstrates a
  long job (P1, burst=20) starving under SJF and SRTF as short jobs arrive,
  automatically flagged by the starvation detector in the output.
- Known Limitations: Supports up to MAX_JOBS = 64 jobs per input file.
