#ifndef COMMON_H
#define COMMON_H

#define MAX_JOBS 64
#define MAX_ID_LEN 32
#define SHM_NAME "/mini_cpu_sched_shm"
#define SEM_REPORT_READY "/mini_cpu_sched_rep_ready"
#define SEM_REPORT_DONE "/mini_cpu_sched_rep_done"

typedef struct {
    char id[MAX_ID_LEN];
    int arrival;
    int burst;
    int completion;
    int turnaround;
    int waiting;
    int response;
} JobMetric;

typedef struct {
    char algorithm[32];
    int quantum;
    int cs_cost;
    int job_count;
    int context_switches;
    int total_time;
    double avg_waiting;
    double avg_turnaround;
    double avg_response;
    JobMetric jobs[MAX_JOBS];
} SharedReport;

#endif
