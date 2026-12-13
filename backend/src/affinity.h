#ifndef AFFINITY_H
#define AFFINITY_H

/* Fixed core slots; workers take CPU_SLOT_WORKER + i. Slots wrap around when
 * there are more threads than cores. */
enum { CPU_SLOT_IO = 0, CPU_SLOT_OUTBOUND = 1, CPU_SLOT_WORKER = 2 };

/* Records the cores this process may use. Call once, before any pinning. */
void affinity_init(void);
int  affinity_cpu_count(void);

/* Names the calling thread and, unless PIN_THREADS=0, pins it to one core. */
void thread_setup(const char *name, int slot);

#endif
