#pragma once
#include <cstddef>
#include <cstdint>

void    format_time(char *buf, size_t size);
int64_t mono_ms();
void    sleep_ms(int64_t ms);
int64_t my_pid();
bool    self_path(char *buf, size_t size);
void    ignore_ctrl_c();