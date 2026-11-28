#include <stdio.h>
#include <stdlib.h>

int main(void) {
    FILE *log_fp = fopen("schedule.log", "w");
    if (!log_fp) {
        perror("logger: fopen schedule.log");
        return 1;
    }

    char line[512];
    while (fgets(line, sizeof(line), stdin) != NULL) {
        fputs(line, log_fp);
        fflush(log_fp);
    }

    fclose(log_fp);
    return 0;
}
