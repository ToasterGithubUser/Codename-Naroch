#ifndef _KERNEL_TASK_H
#define _KERNEL_TASK_H

#include <stdint.h>
#include <stddef.h>
#include <kernel/ring3.h>

/* Task/process control, wait states, scheduling, and per-task IPC state. */
#define TASK_KEY_EVENT_CAPACITY 32

/* A queued keyboard event with its keycode, release state, and character. */
typedef struct {
    uint16_t key;
    uint8_t pressed;
    uint8_t character;
    uint16_t dropped;
} task_key_event_t;

/* Lifecycle state used by scheduler and wait-exit bookkeeping. */
typedef enum {
    TASK_RUNNING,
    TASK_READY,
    TASK_BLOCKED,
    TASK_ZOMBIE
} task_state_t;

typedef enum {
    TASK_WAIT_NONE,
    TASK_WAIT_PROCESS,
    TASK_WAIT_STDIN,
    TASK_WAIT_TIMER
} task_wait_kind_t;

/* Per-process scheduler, wait, memory, and input state. */
typedef struct task {
    int pid;
    uint32_t esp;
    int parent_pid;
    int exit_status;
    int wait_pid;
    uint32_t wake_tick;
    uint32_t wait_status_address;
    uint32_t wait_buffer;
    uint32_t wait_length;
    char stdin_buffer[128];
    uint16_t stdin_head;
    uint16_t stdin_count;
    uint16_t stdin_ready;
    task_key_event_t key_events[TASK_KEY_EVENT_CAPACITY];
    uint8_t key_event_head;
    uint8_t key_event_count;
    uint16_t key_event_dropped;
    uint8_t key_state[64];
    task_wait_kind_t wait_kind;
    uint32_t kernel_stack_top;
    uint32_t* page_directory;
    uint32_t heap_start;
    uint32_t heap_break;
    volatile ring3_test_state_t* user_test_state;
    task_state_t state;
    struct task* next;
} task_t;

extern task_t* current_task;

void tasking_install(void);
task_t* task_create_kernel(void (*entry_point)(void));
task_t* task_create_user(const void* code, size_t code_size, uint32_t pid);
int task_create_elf(const void* image, size_t image_size,
                    int argc, const char* const argv[], int parent_pid,
                    int* process_id);
void task_process_exit(int status);
int task_wait_process(int pid, uint32_t status_address);
int task_process_status(int pid, int* status);
int task_read_stdin(uint32_t user_buffer, uint32_t length);
void task_stdin_feed(int pid, char character);
void task_switch(void);
void task_start(void);
void task_yield(void);
void task_sleep_ticks(uint32_t ticks);
void task_wake_timers(uint32_t ticks);
void task_keyboard_feed(int pid, const task_key_event_t* event);
void task_keyboard_clear(int pid);
int task_keyboard_poll(uint32_t user_event_address);
int task_keyboard_is_down(uint16_t key);

#endif
