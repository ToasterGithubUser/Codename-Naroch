#ifndef _KERNEL_SHELL_H
#define _KERNEL_SHELL_H

/* Kernel command-line editing, history, execution, and terminal capture API. */
// Добавляет символ в буфер командной строки
void shell_input_char(char c);
void shell_process_pending(void);
void shell_history_up(void);
void shell_history_down(void);

// Вызывается при нажатии Enter для обработки накопленной строки
void shell_execute(void);
// Executes a command for a registered GUI terminal and captures its output.
int shell_execute_gui(int owner_pid, const char* command);

// Выводит приглашение к вводу (например, "naroch> ")
void shell_prompt(void);

#endif
