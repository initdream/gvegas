#include "util.h"

#include <stdarg.h>
#include <stdio.h>

#define LOG_NAME "debug.log"

int debugPrintf(const char *text, ...) {
  va_list list;
  static FILE *f;

  if (!f) f = fopen(LOG_NAME, "a");
  if (f) {
    va_start(list, text);
    vfprintf(f, text, list);
    va_end(list);
    fflush(f);
  }

  va_start(list, text);
  vprintf(text, list);
  va_end(list);

  return 0;
}
