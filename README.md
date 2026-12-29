<div align="center">

# ⚙️ Mini CPU Scheduler

**A live CPU scheduler built with threads, semaphores, pipes and shared memory.**<br>
FCFS · SJF · SRTF · Round Robin, written in C for Linux.

![Language](https://img.shields.io/badge/language-C-555555?style=for-the-badge)
![Platform](https://img.shields.io/badge/platform-Linux-111111?style=for-the-badge)
![POSIX](https://img.shields.io/badge/POSIX-threads%20%7C%20semaphores%20%7C%20shm-2ea44f?style=for-the-badge)
![Course](https://img.shields.io/badge/FAST--NUCES-Operating%20Systems%20Lab-orange?style=for-the-badge)

<img src="docs/images/rr_gantt.png" width="720" alt="Round Robin Gantt chart and metrics">

</div>

---

## 📚 Contents

[About](#-about) · [Architecture](#-architecture) · [Quick start](#-quick-start) · [Algorithms](#-the-four-algorithms) · [IPC](#-processes-pipes-and-shared-memory) · [Test workloads](#-test-workloads) · [Bonus](#-bonus-context-switch-cost) · [Synchronisation](#-synchronisation-design) · [Structure](#-project-structure) · [Team](#-team)

---

## 💡 About

An operating system has to decide which process gets the CPU, for how long, and what happens when it switches. This project does exactly that in a small, live simulation.

- **Every job is a real POSIX thread.** The dispatcher decides which one may run by posting that thread's own semaphore.
- **A separate arrival thread** puts jobs into the ready queue at their arrival time while the scheduler is already running.
- **A logger process** receives events through a pipe (`fork` + `pipe` + `dup2`) and writes `schedule.log`.
- **A report process** (`fork` + `exec`) reads the final metrics from POSIX shared memory.
- **No busy waiting.** Every wait is a mutex or a semaphore.

It also covers idle time, context-switch counting, a context-switch cost option, and a starvation demo.

## 🎬 Demo

![Demo](docs/demo.gif)

[Watch the full demo video](https://cdn.jsdelivr.net/gh/ahmsaeed0967/Mini-CPU-Scheduler@main/docs/demo.mp4) (61 seconds, no sound)

## 🧩 Architecture

```mermaid
flowchart LR
    F[(jobs.txt)] --> A[Arrival thread]
    A -->|enqueue| Q[Ready queue<br/>state_mutex]
    Q -->|dequeue| D{{Dispatcher<br/>FCFS · SJF · SRTF · RR}}
    D -->|sem_post run_sem| J1[Job thread P1]
    D -->|sem_post run_sem| J2[Job thread P2]
    D -->|sem_post run_sem| J3[Job thread Pn]
    J1 -->|sem_post done_sem| D
    J2 -->|sem_post done_sem| D
    J3 -->|sem_post done_sem| D
    D -->|pipe + dup2| L[Logger process]
    L --> LOG[(schedule.log)]
    D -->|shared memory + semaphore| R[Report process]
    R --> OUT[Final report]
```

A job thread blocks on its own `run_sem` and can only run after the dispatcher posts it. That is how the program decides which job currently "has the CPU".

## 🚀 Quick start

```bash
git clone https://github.com/ahmsaeed0967/Mini-CPU-Scheduler.git
cd Mini-CPU-Scheduler

make                                   # builds scheduler, logger and report (no warnings)

./scheduler inputs/jobs1.txt fcfs      # one algorithm: fcfs | sjf | srtf | rr
./scheduler inputs/jobs1.txt rr 2      # Round Robin with quantum 2
./scheduler inputs/jobs1.txt all 2     # every algorithm + comparison table

./scheduler inputs/jobs4_starvation.txt all 2 1   # with context-switch cost = 1
NO_COLOR=1 ./scheduler inputs/jobs1.txt rr 2      # plain text, no colours

make clean
```

Usage: `./scheduler <input_file> <fcfs|sjf|srtf|rr|all> [quantum] [cs_cost]`

Input format (`#` starts a comment, jobs need not be sorted):

```
# job_id  arrival  burst
P1 0 5
P2 1 3
P3 2 8
```

<div align="center">
<img src="docs/images/01_build.png" width="640" alt="make output">
</div>

Bad input is rejected with a clear message: a missing file, an empty file, negative numbers and duplicate job IDs.

<div align="center">
<img src="docs/images/02_bad_input.png" width="640" alt="input validation">
</div>

## 🧠 The four algorithms

All examples use `inputs/jobs1.txt`: **P1** (arrival 0, burst 5), **P2** (1, 3), **P3** (2, 8).

| Algorithm | Rule | Preemptive | Avg waiting | Context switches |
| --- | --- | :---: | :---: | :---: |
| **FCFS** | Run jobs in arrival order | No | 3.33 | 2 |
| **SJF** | Pick the ready job with the shortest burst | No | 3.33 | 2 |
| **SRTF** | Always run the job with the least time left | Yes | 3.00 | 3 |
| **Round Robin** (q = 2) | One quantum each, then back of the queue | Yes | 6.00 | 7 |

### FCFS

<img src="docs/images/fcfs_gantt.png" width="640" alt="FCFS Gantt chart">

<details>
<summary>▶ Live execution (one line per time unit)</summary>
<br>
<img src="docs/images/fcfs_trace.png" width="640" alt="FCFS live execution">
</details>

### SJF

<img src="docs/images/sjf_gantt.png" width="640" alt="SJF Gantt chart">

<details>
<summary>▶ Live execution</summary>
<br>
<img src="docs/images/sjf_trace.png" width="640" alt="SJF live execution">
</details>

### SRTF

P1 is preempted at `t=1` when the shorter P2 arrives.

<img src="docs/images/srtf_gantt.png" width="640" alt="SRTF Gantt chart">

<details>
<summary>▶ Live execution</summary>
<br>
<img src="docs/images/srtf_trace.png" width="640" alt="SRTF live execution">
</details>

### Round Robin (quantum = 2)

The results match the project brief exactly: completion times 12 / 9 / 16, average turnaround 11.33, waiting 6.00, response 1.00.

<img src="docs/images/rr_gantt.png" width="640" alt="Round Robin Gantt chart">

<details>
<summary>▶ Live execution</summary>
<br>
<img src="docs/images/rr_trace.png" width="640" alt="Round Robin live execution">
</details>

## 🔌 Processes, pipes and shared memory

**Logger (`fork` + `pipe` + `dup2`).** The child turns the read end of the pipe into its standard input and appends every event (arrived, started, resumed, preempted, finished) to `schedule.log`. At the end the parent closes the write end, the logger sees EOF, and `waitpid()` collects it, so no zombie is left.

<div align="center">
<img src="docs/images/rr_log.png" width="560" alt="schedule.log">
</div>

**Report (`fork` + `exec` + POSIX shared memory).** The scheduler writes the final metrics into `/mini_cpu_sched_shm`, then posts a named semaphore. `./report` waits on it, prints the report, and posts a second semaphore so the scheduler can clean everything up.

<div align="center">
<img src="docs/images/rr_shm.png" width="640" alt="shared memory report">
</div>

**Threads at runtime.** With the 10-job workload, `ps` shows one `scheduler` process with 12 threads (main + 10 jobs + arrival thread) and the `logger` as its child.

<img src="docs/images/ps_threads.png" width="760" alt="ps output showing threads">

## 🧪 Test workloads

| File | What it tests |
| --- | --- |
| `inputs/jobs1.txt` | Sample from the project brief (verifies Round Robin q = 2 exactly) |
| `inputs/jobs2.txt` | All jobs arrive at time 0, file deliberately unsorted |
| `inputs/jobs3.txt` | 10 jobs with idle gaps (CPU idle at t = 5–8 and t = 19–22) |
| `inputs/jobs4_starvation.txt` | One long job and nine short ones, where the algorithms differ most |

Average waiting time, with context switches in brackets (Round Robin q = 2):

| Input | FCFS | SJF | SRTF | Round Robin |
| --- | :---: | :---: | :---: | :---: |
| jobs1 | 3.33 (2) | 3.33 (2) | **3.00** (3) | 6.00 (7) |
| jobs2 | 10.00 (3) | **5.00** (3) | **5.00** (3) | 10.00 (9) |
| jobs3 | 2.40 (7) | 2.10 (7) | **1.90** (9) | 3.10 (13) |
| jobs4 | 17.10 (9) | 17.10 (9) | **1.80** (10) | 6.10 (13) |

### jobs2: SJF halves the waiting time

<table>
<tr>
<td align="center"><b>FCFS</b> (avg waiting 10.00)<br><img src="docs/images/j2_fcfs.png" width="420"></td>
<td align="center"><b>SJF</b> (avg waiting 5.00)<br><img src="docs/images/j2_sjf.png" width="420"></td>
</tr>
</table>

### jobs3: idle time

The ready queue becomes empty while later jobs have not arrived yet. The CPU shows as `IDLE`, and idle time is not counted as a context switch.

<img src="docs/images/j3_gantt.png" width="820" alt="Gantt chart with IDLE blocks">

<details>
<summary>▶ Live output around the idle gap</summary>
<br>
<img src="docs/images/j3_trace.png" width="640" alt="idle gap in the live output">
</details>

### jobs4: very different results and starvation

FCFS and SJF cannot preempt, so the long job P1 runs first and every short job waits 19 units. SRTF lets the short jobs through (average waiting 1.80), but P1 gets the CPU back only at `t=19` and finishes at 38, which is the starvation risk of SRTF.

<img src="docs/images/j4_srtf.png" width="700" alt="SRTF on jobs4">

<details>
<summary>▶ Comparison tables for all four inputs</summary>
<br>
<img src="docs/images/j1_compare.png" width="640" alt="comparison jobs1">
<img src="docs/images/j2_compare.png" width="640" alt="comparison jobs2">
<img src="docs/images/j3_compare.png" width="640" alt="comparison jobs3">
<img src="docs/images/j4_compare.png" width="640" alt="comparison jobs4">
</details>

## 🎁 Bonus: context-switch cost

The optional fourth argument adds a fixed cost to every context switch (shown as `CS` blocks in the Gantt chart). On `jobs4_starvation.txt` with a cost of 1, a quantum of 1 causes 23 switches and an average waiting time of 22.10, while q = 2 is best of the three at 12.30.

<div align="center">
<img src="docs/images/j4_cs.png" width="720" alt="context switch cost">
</div>

## 🔒 Synchronisation design

| Primitive | Initial value | Purpose |
| --- | :---: | --- |
| `state_mutex` | – | Protects the ready queue, job states, clock, slice length and stop flag |
| `jobs[i].run_sem` | 0 | One per job. The job thread sleeps on it until the dispatcher lets it run |
| `done_sem` | 0 | The job thread tells the dispatcher that its time unit is over |
| `tick_req_sem`, `tick_ack_sem` | 0 | Dispatcher and arrival thread agree on each time-unit boundary |
| `/mini_cpu_sched_rep_ready` | 0 | Posted after the metrics are written, so `./report` never reads half-written data |
| `/mini_cpu_sched_rep_done` | 0 | Posted by `./report` after printing, before the scheduler unlinks everything |

**Conventions**

- One time unit is 50 ms (`TIME_UNIT_US` in `src/scheduler.c`).
- Ties go to the job that arrived earlier, then to the smaller job ID.
- In Round Robin, a job that arrives exactly when a quantum expires enters the queue before the preempted job.
- SRTF preempts only for a strictly shorter remaining time, and equal times keep the running job.
- A context switch is counted only between two different real jobs. The first dispatch and switches to or from `IDLE` are not counted.
- Limit: at most 64 jobs per input file (`MAX_JOBS`).

## 📁 Project structure

```
.
├── src/
│   ├── scheduler.c      # dispatcher, threads, algorithms, metrics, Gantt chart
│   ├── logger.c         # logger process (reads events from stdin)
│   ├── report.c         # report process (reads shared memory)
│   └── common.h         # shared-memory layout and constants
├── inputs/              # jobs1.txt … jobs4_starvation.txt
├── docs/
│   ├── images/          # screenshots used in this README
│   ├── Project_Report.docx
│   └── submission-readme.txt
├── results.txt          # comparison output for every input
└── Makefile
```

## 👥 Team

| Member | Roll no. | Contribution |
| --- | --- | --- |
| **Ahmed Saeed** | 24i2005 | Architecture, live multithreaded engine (arrival thread, job threads, semaphores, `state_mutex`), Round Robin and SRTF preemption |
| **Muhammad Adam** | 22i1792 | Input parser and validation, tie-breaking rules, Gantt chart, metrics |
| **Abdul Qadeer** | 24i2027 | Logger process, shared-memory report process, Makefile, test workloads |

<sub>Operating Systems Lab · FAST-NUCES, Islamabad Campus · November 2026</sub>
