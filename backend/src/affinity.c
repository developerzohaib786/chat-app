#define _GNU_SOURCE
#include "affinity.h"

#include <pthread.h>
#include <sched.h>
#include <string.h>

#include "common.h"
#include "config.h"

/* The cores available at startup. In a container this can be a subset of the
 * machine's cores (docker --cpuset-cpus), so we never assume 0..N-1. */
static int g_cpus[CPU_SETSIZE];
static int g_ncpus = 0;

void affinity_init(void) {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof set, &set) != 0) return;
    for (int i = 0; i < CPU_SETSIZE; i++)
        if (CPU_ISSET(i, &set)) g_cpus[g_ncpus++] = i;
}

int affinity_cpu_count(void) { return g_ncpus; }

void thread_setup(const char *name, int slot) {
    /* visible in `top -H` / `ps -L`; the kernel limit is 15 characters */
    pthread_setname_np(pthread_self(), name);

    if (!cfg.pin_threads || g_ncpus == 0) return;
    int cpu = g_cpus[slot % g_ncpus];
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    int rc = pthread_setaffinity_np(pthread_self(), sizeof set, &set);
    if (rc != 0)
        LOGE("pin %s to CPU %d: %s", name, cpu, strerror(rc));
    else
        LOGI("Thread %s pinned to CPU %d", name, cpu);
}
