#pragma once

// One line, printf-style, to module_link.txt. Also to the console when one is attached.
void log_line(const char* fmt, ...);
void log_set_file(const char* path);
