#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <pthread.h>
#include <semaphore.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <errno.h>
#include "common.h"

/* 1 time unit = 50 ms (adjustable constant; small enough for smooth fast runs) */
#define TIME_UNIT_US 50000
#define MAX_GANTT 1024

typedef struct {
    char id[MAX_ID_LEN];
    int arrival;
    int burst;
    int remaining;
    int first_start;
    int completion;
    int in_queue;
    int arrived;
    int finished;
    sem_t run_sem;
} Job;

typedef struct {
    char label[MAX_ID_LEN];
    int start;
    int end;
} GanttBlock;

typedef struct {
    char algo[32];
    int quantum;
    int cs_cost;
    double avg_wait;
    double avg_turn;
    double avg_resp;
    int switches;
    int starved_count;
} AlgoSummary;

/* Global shared state protected by state_mutex */
static Job jobs[MAX_JOBS];
static int job_count = 0;

static int ready_queue[MAX_JOBS * 4];
static int rq_head = 0;
static int rq_tail = 0;
static int rq_size = 0;

static int current_time = 0;
static int active_job_idx = -1;
static int slice_to_run = 0;
static int stop_threads = 0;
static int silent_mode = 0;

static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static sem_t done_sem;
static sem_t tick_req_sem;
static sem_t tick_ack_sem;

static FILE *logger_stream = NULL;
static pid_t logger_pid = -1;
static char bin_dir[512] = ".";

static GanttBlock gantt[MAX_GANTT];
static int gantt_count = 0;

/* --- Decent, Soft 256-Color Palette (enabled unless NO_COLOR env var is set) --- */
static int use_ansi_color(void) {
    return (getenv("NO_COLOR") == NULL);
}

static const char *ansi_reset(void)  { return use_ansi_color() ? "\033[0m" : ""; }
static const char *ansi_bold(void)   { return use_ansi_color() ? "\033[1m" : ""; }
static const char *ansi_muted(void)  { return use_ansi_color() ? "\033[38;5;245m" : ""; }
static const char *ansi_teal(void)   { return use_ansi_color() ? "\033[38;5;73m" : ""; }
static const char *ansi_amber(void)  { return use_ansi_color() ? "\033[38;5;179m" : ""; }
static const char *ansi_coral(void)  { return use_ansi_color() ? "\033[38;5;174m" : ""; }
static const char *ansi_sage(void)   { return use_ansi_color() ? "\033[38;5;108m" : ""; }

/* Soft, muted pill/block colors for Gantt chart blocks (pleasant on dark & light terminals) */
static const char *job_block_color(const char *label) {
    if (!use_ansi_color()) return "";
    if (strcmp(label, "IDLE") == 0) return "\033[48;5;238;38;5;250m";      /* Soft slate gray */
    if (strcmp(label, "CS") == 0)   return "\033[48;5;131;38;5;255;1m";    /* Muted terracotta */

    static const char *palette[] = {
        "\033[48;5;67;38;5;255;1m",   /* Steel Blue */
        "\033[48;5;65;38;5;255;1m",   /* Sage Green */
        "\033[48;5;137;38;5;255;1m",  /* Warm Sand / Ochre */
        "\033[48;5;96;38;5;255;1m",   /* Dusty Plum */
        "\033[48;5;66;38;5;255;1m",   /* Muted Teal */
        "\033[48;5;103;38;5;255;1m",  /* Periwinkle Slate */
        "\033[48;5;101;38;5;255;1m",  /* Olive Moss */
        "\033[48;5;132;38;5;255;1m"   /* Soft Rose */
    };
    unsigned int h = 0;
    for (const char *p = label; *p; p++) {
        h = h * 31u + (unsigned char)(*p);
    }
    return palette[h % 8];
}

/* Matching soft foreground colors for job labels in logs and tables */
static const char *job_text_color(const char *label) {
    if (!use_ansi_color()) return "";
    if (strcmp(label, "IDLE") == 0) return "\033[38;5;245m";
    static const char *fg[] = {
        "\033[38;5;74;1m",  /* Soft Sky Blue */
        "\033[38;5;108;1m", /* Soft Sage Green */
        "\033[38;5;179;1m", /* Soft Amber */
        "\033[38;5;139;1m", /* Soft Lavender */
        "\033[38;5;73;1m",  /* Soft Teal */
        "\033[38;5;110;1m", /* Soft Periwinkle */
        "\033[38;5;143;1m", /* Soft Olive */
        "\033[38;5;174;1m"  /* Soft Coral */
    };
    unsigned int h = 0;
    for (const char *p = label; *p; p++) {
        h = h * 31u + (unsigned char)(*p);
    }
    return fg[h % 8];
}

/* --- Helper Queue Functions (called under state_mutex) --- */
static void rq_clear(void) {
    rq_head = 0;
    rq_tail = 0;
    rq_size = 0;
}

static void rq_push(int idx) {
    int cap = MAX_JOBS * 4;
    ready_queue[rq_tail] = idx;
    rq_tail = (rq_tail + 1) % cap;
    rq_size++;
}

static int rq_pop_front(void) {
    if (rq_size == 0) return -1;
    int cap = MAX_JOBS * 4;
    int val = ready_queue[rq_head];
    rq_head = (rq_head + 1) % cap;
    rq_size--;
    return val;
}

static void rq_remove_at(int pos_offset) {
    int cap = MAX_JOBS * 4;
    for (int i = pos_offset; i < rq_size - 1; i++) {
        int cur = (rq_head + i) % cap;
        int nxt = (rq_head + i + 1) % cap;
        ready_queue[cur] = ready_queue[nxt];
    }
    rq_tail = (rq_tail - 1 + cap) % cap;
    rq_size--;
}

/* Compare two job IDs: numeric if both have numbers (P2 < P10), else strcmp */
static int compare_job_id(const char *id_a, const char *id_b) {
    const char *pa = id_a;
    const char *pb = id_b;
    while (*pa && !isdigit((unsigned char)*pa)) pa++;
    while (*pb && !isdigit((unsigned char)*pb)) pb++;

    if (*pa && *pb) {
        long num_a = strtol(pa, NULL, 10);
        long num_b = strtol(pb, NULL, 10);
        if (num_a != num_b) {
            return (num_a < num_b) ? -1 : 1;
        }
    }
    return strcmp(id_a, id_b);
}

/* Tie-breaker: earlier arrival -> smaller job ID */
static int compare_tie(int a, int b) {
    if (jobs[a].arrival != jobs[b].arrival) {
        return (jobs[a].arrival < jobs[b].arrival) ? -1 : 1;
    }
    return compare_job_id(jobs[a].id, jobs[b].id);
}

/* Pick next job index from ready queue based on algorithm */
static int pick_next_job(const char *algo) {
    if (rq_size == 0) return -1;
    int cap = MAX_JOBS * 4;

    if (strcmp(algo, "fcfs") == 0 || strcmp(algo, "rr") == 0) {
        return rq_pop_front();
    }

    int best_offset = 0;
    int best_idx = ready_queue[rq_head];

    for (int i = 1; i < rq_size; i++) {
        int idx = ready_queue[(rq_head + i) % cap];
        int metric_idx = (strcmp(algo, "sjf") == 0) ? jobs[idx].burst : jobs[idx].remaining;
        int metric_best = (strcmp(algo, "sjf") == 0) ? jobs[best_idx].burst : jobs[best_idx].remaining;

        if (metric_idx < metric_best || (metric_idx == metric_best && compare_tie(idx, best_idx) < 0)) {
            best_idx = idx;
            best_offset = i;
        }
    }
    rq_remove_at(best_offset);
    return best_idx;
}

/* Peek shortest remaining time in ready queue for SRTF preemption check */
static int peek_shortest_remaining(void) {
    if (rq_size == 0) return -1;
    int cap = MAX_JOBS * 4;
    int best_idx = ready_queue[rq_head];
    for (int i = 1; i < rq_size; i++) {
        int idx = ready_queue[(rq_head + i) % cap];
        if (jobs[idx].remaining < jobs[best_idx].remaining ||
            (jobs[idx].remaining == jobs[best_idx].remaining && compare_tie(idx, best_idx) < 0)) {
            best_idx = idx;
        }
    }
    return best_idx;
}

/* --- Logger Helper (Part 5) --- */
static void send_log(const char *algo, int t, const char *event) {
    if (logger_stream != NULL) {
        fprintf(logger_stream, "[%s] [t=%d] %s\n", algo, t, event);
        fflush(logger_stream);
    }
}

/* --- Gantt Recorder --- */
static void record_gantt(const char *label, int start, int end) {
    if (start >= end) return;
    if (gantt_count > 0 && strcmp(gantt[gantt_count - 1].label, label) == 0 &&
        gantt[gantt_count - 1].end == start) {
        gantt[gantt_count - 1].end = end;
        return;
    }
    if (gantt_count < MAX_GANTT) {
        snprintf(gantt[gantt_count].label, MAX_ID_LEN, "%s", label);
        gantt[gantt_count].start = start;
        gantt[gantt_count].end = end;
        gantt_count++;
    }
}

/* --- Part 1: Input Parser & Validation --- */
static char *read_full_line(FILE *fp) {
    size_t cap = 256;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf) return NULL;

    int ch;
    while ((ch = fgetc(fp)) != EOF) {
        if (len + 1 >= cap) {
            cap *= 2;
            char *tmp = realloc(buf, cap);
            if (!tmp) {
                free(buf);
                return NULL;
            }
            buf = tmp;
        }
        buf[len++] = (char)ch;
        if (ch == '\n') break;
    }

    if (len == 0 && ch == EOF) {
        free(buf);
        return NULL;
    }

    buf[len] = '\0';
    return buf;
}

static int parse_non_neg_int_strict(const char *tok, int *out_val, int allow_zero) {
    if (!tok || *tok == '\0') return -1;
    const char *s = tok;
    if (*s == '+' || *s == '-') {
        if (*s == '-') return -1;
        s++;
    }
    if (*s == '\0') return -1;
    for (const char *c = s; *c != '\0'; c++) {
        if (!isdigit((unsigned char)*c)) return -1;
    }

    errno = 0;
    char *endptr = NULL;
    long long val = strtoll(tok, &endptr, 10);
    if (errno == ERANGE || endptr == tok || *endptr != '\0') {
        return -1;
    }
    if (val < 0 || val > 1000000LL) {
        return -1;
    }
    if (!allow_zero && val <= 0) {
        return -1;
    }
    *out_val = (int)val;
    return 0;
}

static int parse_input_file(const char *filename, Job out_jobs[], int *out_count) {
    FILE *fp = fopen(filename, "r");
    if (!fp) {
        fprintf(stderr, "Error: Cannot open input file '%s': %s\n", filename, strerror(errno));
        return -1;
    }

    char *line = NULL;
    int count = 0;
    int line_num = 0;

    while ((line = read_full_line(fp)) != NULL) {
        line_num++;
        char *p = line;
        while (isspace((unsigned char)*p)) p++;
        if (*p == '\0' || *p == '#') {
            free(line);
            continue;
        }

        char id_tok[128], arr_tok[128], burst_tok[128], extra_tok[128];
        int items = sscanf(p, "%127s %127s %127s %127s", id_tok, arr_tok, burst_tok, extra_tok);
        if (items != 3) {
            fprintf(stderr, "Error: Invalid format on line %d of '%s'. Expected: <job_id> <arrival> <burst>\n",
                    line_num, filename);
            free(line);
            fclose(fp);
            return -1;
        }

        int arr = 0, burst = 0;
        if (parse_non_neg_int_strict(arr_tok, &arr, 1) != 0 ||
            parse_non_neg_int_strict(burst_tok, &burst, 0) != 0) {
            fprintf(stderr, "Error: Invalid or out-of-range arrival/burst value on line %d.\n", line_num);
            free(line);
            fclose(fp);
            return -1;
        }

        if (count >= MAX_JOBS) {
            fprintf(stderr, "Error: Too many jobs (max supported is %d).\n", MAX_JOBS);
            free(line);
            fclose(fp);
            return -1;
        }

        for (int i = 0; i < count; i++) {
            if (strcmp(out_jobs[i].id, id_tok) == 0) {
                fprintf(stderr, "Error: Duplicate job ID '%s' found on line %d.\n", id_tok, line_num);
                free(line);
                fclose(fp);
                return -1;
            }
        }

        memset(&out_jobs[count], 0, sizeof(Job));
        size_t id_len = strlen(id_tok);
        if (id_len >= MAX_ID_LEN) id_len = MAX_ID_LEN - 1;
        memcpy(out_jobs[count].id, id_tok, id_len);
        out_jobs[count].id[id_len] = '\0';
        out_jobs[count].arrival = arr;
        out_jobs[count].burst = burst;
        out_jobs[count].remaining = burst;
        out_jobs[count].first_start = -1;
        out_jobs[count].completion = -1;
        count++;
        free(line);
    }

    fclose(fp);

    if (count == 0) {
        fprintf(stderr, "Error: Input file '%s' contains no valid jobs.\n", filename);
        return -1;
    }

    *out_count = count;
    return 0;
}

/* --- Part 3: Arrival Thread --- */
static const char *active_algo_name = "";

static void *arrival_thread_fn(void *arg) {
    (void)arg;
    while (1) {
        sem_wait(&tick_req_sem);

        pthread_mutex_lock(&state_mutex);
        if (stop_threads) {
            pthread_mutex_unlock(&state_mutex);
            sem_post(&tick_ack_sem);
            break;
        }

        int t = current_time;
        int newly[MAX_JOBS];
        int newly_cnt = 0;
        for (int i = 0; i < job_count; i++) {
            if (!jobs[i].arrived && jobs[i].arrival == t) {
                newly[newly_cnt++] = i;
            }
        }

        for (int i = 0; i < newly_cnt - 1; i++) {
            for (int j = i + 1; j < newly_cnt; j++) {
                if (compare_job_id(jobs[newly[i]].id, jobs[newly[j]].id) > 0) {
                    int tmp = newly[i];
                    newly[i] = newly[j];
                    newly[j] = tmp;
                }
            }
        }

        for (int k = 0; k < newly_cnt; k++) {
            int idx = newly[k];
            jobs[idx].arrived = 1;
            jobs[idx].in_queue = 1;
            rq_push(idx);

            char msg[128];
            snprintf(msg, sizeof(msg), "Job %s arrived (burst=%d)", jobs[idx].id, jobs[idx].burst);
            send_log(active_algo_name, t, msg);
        }

        pthread_mutex_unlock(&state_mutex);
        sem_post(&tick_ack_sem);
    }
    return NULL;
}

/* --- Part 3: Per-Job Thread --- */
static void *job_thread_fn(void *arg) {
    int idx = *(int *)arg;
    free(arg);

    while (1) {
        sem_wait(&jobs[idx].run_sem);

        pthread_mutex_lock(&state_mutex);
        if (stop_threads) {
            pthread_mutex_unlock(&state_mutex);
            break;
        }
        int units = slice_to_run;
        pthread_mutex_unlock(&state_mutex);

        for (int u = 0; u < units; u++) {
            usleep(TIME_UNIT_US);

            pthread_mutex_lock(&state_mutex);
            int t_now = current_time;
            jobs[idx].remaining--;
            int rem = jobs[idx].remaining;
            if (!silent_mode) {
                printf("%s[t=%d]%s %s%s%s running %s(remaining %d)%s\n",
                       ansi_muted(), t_now, ansi_reset(),
                       job_text_color(jobs[idx].id), jobs[idx].id, ansi_reset(),
                       ansi_muted(), rem, ansi_reset());
                fflush(stdout);
            }
            current_time++;
            pthread_mutex_unlock(&state_mutex);
        }

        sem_post(&done_sem);
    }
    return NULL;
}

/* --- Part 6: Write metrics to POSIX Shared Memory & Launch Report Process --- */
static void run_shared_memory_report(const SharedReport *data) {
    char report_path[600];
    snprintf(report_path, sizeof(report_path), "%s/report", bin_dir);
    if (access(report_path, X_OK) != 0) {
        snprintf(report_path, sizeof(report_path), "./report");
    }
    if (access(report_path, X_OK) != 0) {
        fprintf(stderr, "Error: report binary not executable; skipping shared-memory report.\n");
        return;
    }

    shm_unlink(SHM_NAME);
    sem_unlink(SEM_REPORT_READY);
    sem_unlink(SEM_REPORT_DONE);

    sem_t *sem_ready = sem_open(SEM_REPORT_READY, O_CREAT | O_EXCL, 0666, 0);
    sem_t *sem_done = sem_open(SEM_REPORT_DONE, O_CREAT | O_EXCL, 0666, 0);
    if (sem_ready == SEM_FAILED || sem_done == SEM_FAILED) {
        perror("scheduler: sem_open report");
        shm_unlink(SHM_NAME);
        return;
    }

    int shm_fd = shm_open(SHM_NAME, O_CREAT | O_RDWR, 0666);
    if (shm_fd < 0) {
        perror("scheduler: shm_open");
        sem_close(sem_ready);
        sem_close(sem_done);
        sem_unlink(SEM_REPORT_READY);
        sem_unlink(SEM_REPORT_DONE);
        return;
    }

    if (ftruncate(shm_fd, sizeof(SharedReport)) != 0) {
        perror("scheduler: ftruncate");
        close(shm_fd);
        shm_unlink(SHM_NAME);
        sem_close(sem_ready);
        sem_close(sem_done);
        sem_unlink(SEM_REPORT_READY);
        sem_unlink(SEM_REPORT_DONE);
        return;
    }

    SharedReport *shm_ptr = mmap(NULL, sizeof(SharedReport), PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
    if (shm_ptr == MAP_FAILED) {
        perror("scheduler: mmap");
        close(shm_fd);
        shm_unlink(SHM_NAME);
        sem_close(sem_ready);
        sem_close(sem_done);
        sem_unlink(SEM_REPORT_READY);
        sem_unlink(SEM_REPORT_DONE);
        return;
    }

    memcpy(shm_ptr, data, sizeof(SharedReport));

    pid_t pid = fork();
    if (pid < 0) {
        perror("scheduler: fork report");
    } else if (pid == 0) {
        execl(report_path, "report", (char *)NULL);
        perror("scheduler: execl report");
        _exit(1);
    } else {
        sem_post(sem_ready);
        sem_wait(sem_done);
        waitpid(pid, NULL, 0);
    }

    munmap(shm_ptr, sizeof(SharedReport));
    close(shm_fd);
    shm_unlink(SHM_NAME);

    sem_close(sem_ready);
    sem_close(sem_done);
    sem_unlink(SEM_REPORT_READY);
    sem_unlink(SEM_REPORT_DONE);
}

/* --- Print Visual Decent-Colored Boxed Gantt Chart & Per-Job Metrics (Part 4) --- */
static void print_gantt_and_metrics(const SharedReport *rep, int show_starvation_note) {
    printf("\n%s%sGantt Chart (%s", ansi_bold(), ansi_teal(), rep->algorithm);
    if (rep->quantum > 0) printf(", q=%d", rep->quantum);
    if (rep->cs_cost > 0) printf(", cs_cost=%d", rep->cs_cost);
    printf("):%s\n", ansi_reset());

    int widths[MAX_GANTT];
    for (int i = 0; i < gantt_count; i++) {
        int dur = gantt[i].end - gantt[i].start;
        int min_w = (int)strlen(gantt[i].label) + 2;
        int prop_w = dur * 2 + 2;
        if (prop_w > 16) prop_w = 16;
        widths[i] = (prop_w > min_w) ? prop_w : min_w;
    }

    /* Top border */
    printf("%s", ansi_muted());
    for (int i = 0; i < gantt_count; i++) {
        printf("+");
        for (int s = 0; s < widths[i]; s++) printf("-");
    }
    printf("+%s\n", ansi_reset());

    /* Soft-colored middle bar with centered job labels */
    for (int i = 0; i < gantt_count; i++) {
        int lbl_len = (int)strlen(gantt[i].label);
        int pad_total = widths[i] - lbl_len;
        int pad_left = pad_total / 2;
        int pad_right = pad_total - pad_left;
        printf("%s|%s%s%*s%s%*s%s",
               ansi_muted(), ansi_reset(),
               job_block_color(gantt[i].label),
               pad_left, "", gantt[i].label, pad_right, "",
               ansi_reset());
    }
    printf("%s|%s\n", ansi_muted(), ansi_reset());

    /* Bottom border */
    printf("%s", ansi_muted());
    for (int i = 0; i < gantt_count; i++) {
        printf("+");
        for (int s = 0; s < widths[i]; s++) printf("-");
    }
    printf("+%s\n", ansi_reset());

    /* Aligned timeline numbers underneath each block boundary */
    printf("%s%-*d", ansi_bold(), widths[0] + 1, gantt[0].start);
    for (int i = 0; i < gantt_count; i++) {
        int next_w = (i + 1 < gantt_count) ? (widths[i + 1] + 1) : 1;
        printf("%-*d", next_w, gantt[i].end);
    }
    printf("%s\n\n", ansi_reset());

    printf("%s%-8s %-8s %-8s %-12s %-12s %-10s %-10s%s\n",
           ansi_bold(), "Job", "Arrival", "Burst", "Completion", "Turnaround", "Waiting", "Response", ansi_reset());
    printf("%s------------------------------------------------------------------------%s\n", ansi_muted(), ansi_reset());
    for (int i = 0; i < rep->job_count; i++) {
        const JobMetric *j = &rep->jobs[i];
        printf("%s%-8s%s %-8d %-8d %-12d %-12d %-10d %-10d\n",
               job_text_color(j->id), j->id, ansi_reset(),
               j->arrival, j->burst, j->completion,
               j->turnaround, j->waiting, j->response);
    }
    printf("%s------------------------------------------------------------------------%s\n", ansi_muted(), ansi_reset());
    printf("%s%s%-8s %-8s %-8s %-12s %-12.2f %-10.2f %-10.2f%s\n",
           ansi_bold(), ansi_sage(), "Average", "", "", "",
           rep->avg_turnaround, rep->avg_waiting, rep->avg_response, ansi_reset());
    printf("%sContext Switches:%s %d\n", ansi_bold(), ansi_reset(), rep->context_switches);

    if (show_starvation_note) {
        int starved = 0;
        for (int i = 0; i < rep->job_count; i++) {
            const JobMetric *j = &rep->jobs[i];
            if (j->waiting >= 3 * j->burst && j->waiting >= 10) {
                if (!starved) {
                    printf("\n%s%s[STARVATION ALERT] Under %s, long job(s) suffered severe starvation:%s\n",
                           ansi_bold(), ansi_coral(), rep->algorithm, ansi_reset());
                }
                printf("  -> %s (burst=%d) waited %d time units (%.1fx its burst) while shorter jobs bypassed it!\n",
                       j->id, j->burst, j->waiting, (double)j->waiting / j->burst);
                starved++;
            }
        }
    }
}

/* --- Run One Algorithm Simulation --- */
static AlgoSummary run_algorithm(const Job base_jobs[], int count, const char *algo,
                                 int quantum, int cs_cost, int send_shm_report, int show_starvation) {
    pthread_mutex_lock(&state_mutex);
    job_count = count;
    for (int i = 0; i < count; i++) {
        jobs[i] = base_jobs[i];
        jobs[i].remaining = jobs[i].burst;
        jobs[i].first_start = -1;
        jobs[i].completion = -1;
        jobs[i].in_queue = 0;
        jobs[i].arrived = 0;
        jobs[i].finished = 0;
        sem_init(&jobs[i].run_sem, 0, 0);
    }
    rq_clear();
    current_time = 0;
    active_job_idx = -1;
    slice_to_run = 0;
    stop_threads = 0;
    gantt_count = 0;
    active_algo_name = algo;
    pthread_mutex_unlock(&state_mutex);

    sem_init(&done_sem, 0, 0);
    sem_init(&tick_req_sem, 0, 0);
    sem_init(&tick_ack_sem, 0, 0);

    pthread_t arr_tid;
    pthread_t job_tids[MAX_JOBS];
    pthread_create(&arr_tid, NULL, arrival_thread_fn, NULL);
    for (int i = 0; i < count; i++) {
        int *arg = malloc(sizeof(int));
        *arg = i;
        pthread_create(&job_tids[i], NULL, job_thread_fn, arg);
    }

    if (!silent_mode) {
        printf("\n%s%s>>> Running Algorithm: %s", ansi_bold(), ansi_teal(), algo);
        if (strcmp(algo, "rr") == 0) printf(" (quantum = %d)", quantum);
        if (cs_cost > 0) printf(" (context switch cost = %d)", cs_cost);
        printf(" <<<%s\n", ansi_reset());
    }

    int completed_jobs = 0;
    int last_job_idx = -1;
    int context_switches = 0;
    int rr_slice_used = 0;

    sem_post(&tick_req_sem);
    sem_wait(&tick_ack_sem);

    while (completed_jobs < count) {
        pthread_mutex_lock(&state_mutex);

        if (active_job_idx != -1) {
            if (strcmp(algo, "rr") == 0 && rr_slice_used == quantum) {
                char msg[128];
                snprintf(msg, sizeof(msg), "Job %s preempted (quantum expired, rem=%d)",
                         jobs[active_job_idx].id, jobs[active_job_idx].remaining);
                send_log(algo, current_time, msg);

                jobs[active_job_idx].in_queue = 1;
                rq_push(active_job_idx);
                active_job_idx = -1;
                rr_slice_used = 0;
            } else if (strcmp(algo, "srtf") == 0) {
                int cand = peek_shortest_remaining();
                if (cand != -1 && jobs[cand].remaining < jobs[active_job_idx].remaining) {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "Job %s preempted by %s (rem %d > %d)",
                             jobs[active_job_idx].id, jobs[cand].id,
                             jobs[active_job_idx].remaining, jobs[cand].remaining);
                    send_log(algo, current_time, msg);

                    jobs[active_job_idx].in_queue = 1;
                    rq_push(active_job_idx);
                    active_job_idx = -1;
                }
            }
        }

        if (active_job_idx == -1) {
            int next_idx = pick_next_job(algo);
            if (next_idx != -1) {
                jobs[next_idx].in_queue = 0;

                if (last_job_idx != -1 && last_job_idx != next_idx) {
                    context_switches++;
                    if (!silent_mode) {
                        printf("%s[t=%d] context switch: %s -> %s%s\n",
                               ansi_amber(), current_time,
                               jobs[last_job_idx].id, jobs[next_idx].id, ansi_reset());
                        fflush(stdout);
                    }
                    if (cs_cost > 0) {
                        int cs_start = current_time;
                        pthread_mutex_unlock(&state_mutex);
                        for (int c = 0; c < cs_cost; c++) {
                            usleep(TIME_UNIT_US);
                            pthread_mutex_lock(&state_mutex);
                            current_time++;
                            pthread_mutex_unlock(&state_mutex);

                            sem_post(&tick_req_sem);
                            sem_wait(&tick_ack_sem);
                        }
                        pthread_mutex_lock(&state_mutex);
                        record_gantt("CS", cs_start, current_time);
                    }
                }

                int is_first = (jobs[next_idx].first_start == -1);
                if (is_first) {
                    jobs[next_idx].first_start = current_time;
                }

                char msg[128];
                snprintf(msg, sizeof(msg), "Job %s %s (rem=%d)",
                         jobs[next_idx].id, is_first ? "started" : "resumed", jobs[next_idx].remaining);
                send_log(algo, current_time, msg);

                active_job_idx = next_idx;
                last_job_idx = next_idx;
                rr_slice_used = 0;
            }
        }

        if (active_job_idx == -1) {
            last_job_idx = -1;
            int idle_start = current_time;
            if (!silent_mode) {
                printf("%s[t=%d] CPU IDLE%s\n", ansi_muted(), idle_start, ansi_reset());
                fflush(stdout);
            }
            pthread_mutex_unlock(&state_mutex);

            usleep(TIME_UNIT_US);

            pthread_mutex_lock(&state_mutex);
            current_time++;
            record_gantt("IDLE", idle_start, current_time);
            pthread_mutex_unlock(&state_mutex);

            sem_post(&tick_req_sem);
            sem_wait(&tick_ack_sem);
            continue;
        }

        int run_idx = active_job_idx;
        int unit_start = current_time;
        slice_to_run = 1;
        pthread_mutex_unlock(&state_mutex);

        sem_post(&jobs[run_idx].run_sem);
        sem_wait(&done_sem);

        sem_post(&tick_req_sem);
        sem_wait(&tick_ack_sem);

        pthread_mutex_lock(&state_mutex);
        record_gantt(jobs[run_idx].id, unit_start, current_time);
        rr_slice_used++;

        if (jobs[run_idx].remaining == 0) {
            jobs[run_idx].finished = 1;
            jobs[run_idx].completion = current_time;
            completed_jobs++;

            char msg[128];
            snprintf(msg, sizeof(msg), "Job %s finished", jobs[run_idx].id);
            send_log(algo, current_time, msg);

            active_job_idx = -1;
            rr_slice_used = 0;
        }
        pthread_mutex_unlock(&state_mutex);
    }

    pthread_mutex_lock(&state_mutex);
    stop_threads = 1;
    pthread_mutex_unlock(&state_mutex);

    sem_post(&tick_req_sem);
    pthread_join(arr_tid, NULL);

    for (int i = 0; i < count; i++) {
        sem_post(&jobs[i].run_sem);
        pthread_join(job_tids[i], NULL);
        sem_destroy(&jobs[i].run_sem);
    }
    sem_destroy(&done_sem);
    sem_destroy(&tick_req_sem);
    sem_destroy(&tick_ack_sem);

    SharedReport rep;
    memset(&rep, 0, sizeof(rep));
    snprintf(rep.algorithm, sizeof(rep.algorithm), "%s", algo);
    rep.quantum = (strcmp(algo, "rr") == 0) ? quantum : 0;
    rep.cs_cost = cs_cost;
    rep.job_count = count;
    rep.context_switches = context_switches;
    rep.total_time = current_time;

    double sum_turn = 0.0, sum_wait = 0.0, sum_resp = 0.0;
    int starved = 0;
    for (int i = 0; i < count; i++) {
        JobMetric *m = &rep.jobs[i];
        memcpy(m->id, jobs[i].id, MAX_ID_LEN);
        m->arrival = jobs[i].arrival;
        m->burst = jobs[i].burst;
        m->completion = jobs[i].completion;
        m->turnaround = m->completion - m->arrival;
        m->waiting = m->turnaround - m->burst;
        m->response = jobs[i].first_start - m->arrival;

        sum_turn += m->turnaround;
        sum_wait += m->waiting;
        sum_resp += m->response;
        if (m->waiting >= 3 * m->burst && m->waiting >= 10) starved++;
    }
    rep.avg_turnaround = sum_turn / count;
    rep.avg_waiting = sum_wait / count;
    rep.avg_response = sum_resp / count;

    if (!silent_mode) {
        print_gantt_and_metrics(&rep, show_starvation);
    }

    fflush(stdout);
    if (send_shm_report) {
        run_shared_memory_report(&rep);
    }

    AlgoSummary summary;
    memset(&summary, 0, sizeof(summary));
    if (strcmp(algo, "rr") == 0) {
        snprintf(summary.algo, sizeof(summary.algo), "Round Robin (q=%d)", quantum);
    } else if (strcmp(algo, "fcfs") == 0) {
        strcpy(summary.algo, "FCFS");
    } else if (strcmp(algo, "sjf") == 0) {
        strcpy(summary.algo, "SJF");
    } else if (strcmp(algo, "srtf") == 0) {
        strcpy(summary.algo, "SRTF");
    }
    summary.quantum = quantum;
    summary.cs_cost = cs_cost;
    summary.avg_wait = rep.avg_waiting;
    summary.avg_turn = rep.avg_turnaround;
    summary.avg_resp = rep.avg_response;
    summary.switches = rep.context_switches;
    summary.starved_count = starved;
    return summary;
}

static int parse_cli_int(const char *str, int *out, int min_val) {
    if (!str || *str == '\0') return -1;
    errno = 0;
    char *endptr = NULL;
    long val = strtol(str, &endptr, 10);
    if (errno == ERANGE || endptr == str || *endptr != '\0') return -1;
    if (val < min_val || val > 1000000L) return -1;
    *out = (int)val;
    return 0;
}

static void print_usage(const char *prog) {
    fprintf(stderr, "Usage: %s <input_file> <algorithm> [quantum] [cs_cost]\n", prog);
    fprintf(stderr, "  algorithm : fcfs | sjf | srtf | rr | all\n");
    fprintf(stderr, "  quantum   : positive integer (required for rr or all, default 2 for all)\n");
    fprintf(stderr, "  cs_cost   : optional non-negative integer context-switch cost (default 0)\n");
}

int main(int argc, char *argv[]) {
    if (argc < 3 || argc > 5) {
        print_usage(argv[0]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);

    if (argv[0] && argv[0][0] != '\0') {
        const char *slash = strrchr(argv[0], '/');
        if (slash != NULL) {
            size_t dlen = (size_t)(slash - argv[0]);
            if (dlen < sizeof(bin_dir)) {
                memcpy(bin_dir, argv[0], dlen);
                bin_dir[dlen] = '\0';
            }
        }
    }

    const char *input_file = argv[1];
    const char *algo = argv[2];
    int quantum = 2;
    int cs_cost = 0;

    if (strcmp(algo, "fcfs") != 0 && strcmp(algo, "sjf") != 0 &&
        strcmp(algo, "srtf") != 0 && strcmp(algo, "rr") != 0 && strcmp(algo, "all") != 0) {
        fprintf(stderr, "Error: Unknown algorithm '%s'.\n", algo);
        print_usage(argv[0]);
        return 1;
    }

    if (strcmp(algo, "rr") == 0) {
        if (argc < 4) {
            fprintf(stderr, "Error: Round Robin requires a quantum argument.\n");
            print_usage(argv[0]);
            return 1;
        }
        if (parse_cli_int(argv[3], &quantum, 1) != 0) {
            fprintf(stderr, "Error: Quantum must be a positive integer.\n");
            return 1;
        }
    } else if (argc >= 4) {
        if (parse_cli_int(argv[3], &quantum, 1) != 0) {
            fprintf(stderr, "Error: Quantum must be a positive integer.\n");
            return 1;
        }
    }

    if (argc == 5) {
        if (parse_cli_int(argv[4], &cs_cost, 0) != 0) {
            fprintf(stderr, "Error: Context-switch cost must be a non-negative integer.\n");
            return 1;
        }
    }

    Job base_jobs[MAX_JOBS];
    int count = 0;
    if (parse_input_file(input_file, base_jobs, &count) != 0) {
        return 1;
    }

    char logger_path[600];
    snprintf(logger_path, sizeof(logger_path), "%s/logger", bin_dir);
    if (access(logger_path, X_OK) != 0) {
        snprintf(logger_path, sizeof(logger_path), "./logger");
    }

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        perror("scheduler: pipe");
        return 1;
    }

    logger_pid = fork();
    if (logger_pid < 0) {
        perror("scheduler: fork logger");
        close(pipefd[0]);
        close(pipefd[1]);
        return 1;
    }

    if (logger_pid == 0) {
        close(pipefd[1]);
        if (dup2(pipefd[0], STDIN_FILENO) < 0) {
            perror("logger: dup2");
            _exit(1);
        }
        close(pipefd[0]);
        execl(logger_path, "logger", (char *)NULL);
        fprintf(stderr, "Error: cannot exec logger at '%s'\n", logger_path);
        _exit(1);
    }

    close(pipefd[0]);
    logger_stream = fdopen(pipefd[1], "w");
    if (!logger_stream) {
        perror("scheduler: fdopen pipe");
        close(pipefd[1]);
        waitpid(logger_pid, NULL, 0);
        return 1;
    }

    if (strcmp(algo, "all") != 0) {
        run_algorithm(base_jobs, count, algo, quantum, cs_cost, 1, 1);
    } else {
        AlgoSummary results[4];
        results[0] = run_algorithm(base_jobs, count, "fcfs", 0, cs_cost, 0, 0);
        results[1] = run_algorithm(base_jobs, count, "sjf", 0, cs_cost, 0, 1);
        results[2] = run_algorithm(base_jobs, count, "srtf", 0, cs_cost, 0, 1);
        results[3] = run_algorithm(base_jobs, count, "rr", quantum, cs_cost, 1, 0);

        printf("\n%s%s+======================================================================+%s\n", ansi_bold(), ansi_teal(), ansi_reset());
        printf("%s%s|  ALGORITHM COMPARISON TABLE (Input: %s", ansi_bold(), ansi_teal(), input_file);
        if (cs_cost > 0) printf(", cs_cost=%d", cs_cost);
        printf(")%s\n", ansi_reset());
        printf("%s%s+======================================================================+%s\n", ansi_bold(), ansi_teal(), ansi_reset());
        printf("%s%-22s %-14s %-16s %-14s %-16s%s\n",
               ansi_bold(), "Algorithm", "Avg waiting", "Avg turnaround", "Avg response", "Context switches", ansi_reset());
        printf("%s------------------------------------------------------------------------%s\n", ansi_muted(), ansi_reset());
        for (int i = 0; i < 4; i++) {
            printf("%-22s %-14.2f %-16.2f %-14.2f %-16d\n",
                   results[i].algo, results[i].avg_wait, results[i].avg_turn,
                   results[i].avg_resp, results[i].switches);
        }
        printf("%s%s+======================================================================+%s\n", ansi_bold(), ansi_teal(), ansi_reset());

        if (cs_cost > 0) {
            int quanta[3] = {1, 2, 4};
            AlgoSummary q_res[3];
            silent_mode = 1;
            for (int k = 0; k < 3; k++) {
                q_res[k] = run_algorithm(base_jobs, count, "rr", quanta[k], cs_cost, 0, 0);
            }
            silent_mode = 0;

            printf("\n%s%s[BONUS: CONTEXT-SWITCH COST IMPACT ON ROUND ROBIN (cs_cost = %d)]%s\n",
                   ansi_bold(), ansi_amber(), cs_cost, ansi_reset());
            printf("%s%-22s %-14s %-16s %-14s %-16s%s\n",
                   ansi_bold(), "Round Robin Quantum", "Avg waiting", "Avg turnaround", "Avg response", "Context switches", ansi_reset());
            printf("%s------------------------------------------------------------------------%s\n", ansi_muted(), ansi_reset());
            for (int k = 0; k < 3; k++) {
                printf("%-22s %-14.2f %-16.2f %-14.2f %-16d\n",
                       q_res[k].algo, q_res[k].avg_wait, q_res[k].avg_turn,
                       q_res[k].avg_resp, q_res[k].switches);
            }
            printf("%s========================================================================%s\n", ansi_muted(), ansi_reset());
        }
    }

    fflush(stdout);
    if (logger_stream) {
        fclose(logger_stream);
        logger_stream = NULL;
    }
    if (logger_pid > 0) {
        waitpid(logger_pid, NULL, 0);
    }

    return 0;
}
