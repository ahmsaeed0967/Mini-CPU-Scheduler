#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <semaphore.h>
#include "common.h"

int main(void) {
    int use_color = (getenv("NO_COLOR") == NULL);
    const char *C_BOLD  = use_color ? "\033[1m" : "";
    const char *C_TEAL  = use_color ? "\033[38;5;73m" : "";
    const char *C_SAGE  = use_color ? "\033[38;5;108m" : "";
    const char *C_MUTED = use_color ? "\033[38;5;246m" : "";
    const char *C_RESET = use_color ? "\033[0m" : "";

    sem_t *sem_ready = sem_open(SEM_REPORT_READY, 0);
    if (sem_ready == SEM_FAILED) {
        perror("report: sem_open ready");
        return 1;
    }

    sem_t *sem_done = sem_open(SEM_REPORT_DONE, 0);
    if (sem_done == SEM_FAILED) {
        perror("report: sem_open done");
        sem_close(sem_ready);
        return 1;
    }

    if (sem_wait(sem_ready) != 0) {
        perror("report: sem_wait");
        sem_close(sem_ready);
        sem_close(sem_done);
        return 1;
    }

    int shm_fd = shm_open(SHM_NAME, O_RDONLY, 0666);
    if (shm_fd < 0) {
        perror("report: shm_open");
        sem_post(sem_done);
        sem_close(sem_ready);
        sem_close(sem_done);
        return 1;
    }

    SharedReport *rep = mmap(NULL, sizeof(SharedReport), PROT_READ, MAP_SHARED, shm_fd, 0);
    if (rep == MAP_FAILED) {
        perror("report: mmap");
        close(shm_fd);
        sem_post(sem_done);
        sem_close(sem_ready);
        sem_close(sem_done);
        return 1;
    }

    printf("\n%s%s+======================================================================+%s\n", C_BOLD, C_TEAL, C_RESET);
    printf("%s%s|  SHARED MEMORY FINAL REPORT (Algorithm: %s", C_BOLD, C_TEAL, rep->algorithm);
    if (rep->quantum > 0) printf(", q=%d", rep->quantum);
    if (rep->cs_cost > 0) printf(", cs_cost=%d", rep->cs_cost);
    printf(")%s\n", C_RESET);
    printf("%s%s+======================================================================+%s\n", C_BOLD, C_TEAL, C_RESET);
    printf("%s%-8s %-8s %-8s %-12s %-12s %-10s %-10s%s\n",
           C_BOLD, "Job", "Arrival", "Burst", "Completion", "Turnaround", "Waiting", "Response", C_RESET);
    printf("%s------------------------------------------------------------------------%s\n", C_MUTED, C_RESET);

    for (int i = 0; i < rep->job_count; i++) {
        JobMetric *j = &rep->jobs[i];
        printf("%-8s %-8d %-8d %-12d %-12d %-10d %-10d\n",
               j->id, j->arrival, j->burst, j->completion,
               j->turnaround, j->waiting, j->response);
    }

    printf("%s------------------------------------------------------------------------%s\n", C_MUTED, C_RESET);
    printf("%s%sAverages -> Turnaround: %.2f | Waiting: %.2f | Response: %.2f | Switches: %d%s\n",
           C_BOLD, C_SAGE, rep->avg_turnaround, rep->avg_waiting, rep->avg_response, rep->context_switches, C_RESET);
    printf("%s%s+======================================================================+%s\n\n", C_BOLD, C_TEAL, C_RESET);
    fflush(stdout);

    munmap(rep, sizeof(SharedReport));
    close(shm_fd);

    sem_post(sem_done);
    sem_close(sem_ready);
    sem_close(sem_done);
    return 0;
}
