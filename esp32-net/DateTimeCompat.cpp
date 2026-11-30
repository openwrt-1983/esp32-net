#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

// On the classic ESP32 the newlib strftime()/strptime() objects land in IRAM
// and cost ~5 KB, which is exactly the 4M + WiFi + BLE headroom we need.
// Only the small subset used by this firmware / HTTP date headers is needed,
// so provide local implementations for the no-PSRAM build.
#if defined(KARADIO32_4M_NOPSRAM)

static const char *const kWeekdays[] = {
  "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};
static const char *const kMonths[] = {
  "Jan", "Feb", "Mar", "Apr", "May", "Jun",
  "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

static size_t appendText(char *dst, size_t max, size_t used, const char *text)
{
  size_t len = strlen(text);
  if (used + len >= max) return 0;
  memcpy(dst + used, text, len);
  return used + len;
}

extern "C" size_t strftime(char *s, size_t maxsize, const char *format, const struct tm *t)
{
  if (s == nullptr || format == nullptr || t == nullptr || maxsize == 0) return 0;

  size_t used = 0;
  char num[16];
  while (*format != '\0') {
    const char *text = nullptr;
    if (*format != '%') {
      num[0] = *format;
      num[1] = '\0';
      text = num;
    } else {
      format++;
      if (*format == '\0') break;
      switch (*format) {
        case '%': text = "%"; break;
        case 'Y': snprintf(num, sizeof(num), "%04d", t->tm_year + 1900); text = num; break;
        case 'y': snprintf(num, sizeof(num), "%02d", t->tm_year % 100); text = num; break;
        case 'm': snprintf(num, sizeof(num), "%02d", t->tm_mon + 1); text = num; break;
        case 'd': snprintf(num, sizeof(num), "%02d", t->tm_mday); text = num; break;
        case 'H': snprintf(num, sizeof(num), "%02d", t->tm_hour); text = num; break;
        case 'M': snprintf(num, sizeof(num), "%02d", t->tm_min); text = num; break;
        case 'S': snprintf(num, sizeof(num), "%02d", t->tm_sec); text = num; break;
        case 'a':
          text = (t->tm_wday >= 0 && t->tm_wday < 7) ? kWeekdays[t->tm_wday] : "";
          break;
        case 'b':
        case 'h':
          text = (t->tm_mon >= 0 && t->tm_mon < 12) ? kMonths[t->tm_mon] : "";
          break;
        default:
          num[0] = *format;
          num[1] = '\0';
          text = num;
          break;
      }
    }
    used = appendText(s, maxsize, used, text);
    if (used == 0) return 0;
    format++;
  }
  s[used] = '\0';
  return used;
}

static int matchName(const char **cursor, const char *const names[], int count, int *value)
{
  for (int i = 0; i < count; ++i) {
    size_t len = strlen(names[i]);
    if (strncasecmp(*cursor, names[i], len) == 0) {
      *cursor += len;
      *value = i;
      return 1;
    }
  }
  return 0;
}

static int readNumber(const char **cursor, int digits, int *value)
{
  int n = 0;
  for (int i = 0; i < digits; ++i) {
    if (!isdigit((unsigned char)**cursor)) return 0;
    n = n * 10 + (**cursor - '0');
    (*cursor)++;
  }
  *value = n;
  return 1;
}

extern "C" char *strptime(const char *s, const char *format, struct tm *t)
{
  if (s == nullptr || format == nullptr || t == nullptr) return nullptr;
  memset(t, 0, sizeof(*t));
  t->tm_isdst = -1;

  const char *p = s;
  while (*format != '\0') {
    if (isspace((unsigned char)*format)) {
      while (isspace((unsigned char)*format)) format++;
      while (isspace((unsigned char)*p)) p++;
      continue;
    }
    if (*format != '%') {
      if (*p != *format) return nullptr;
      p++;
      format++;
      continue;
    }

    format++;
    if (*format == '\0') return nullptr;
    int value = 0;
    switch (*format) {
      case '%':
        if (*p != '%') return nullptr;
        p++;
        break;
      case 'a':
      case 'A':
        if (!matchName(&p, kWeekdays, 7, &value)) return nullptr;
        t->tm_wday = value;
        break;
      case 'b':
      case 'B':
      case 'h':
        if (!matchName(&p, kMonths, 12, &value)) return nullptr;
        t->tm_mon = value;
        break;
      case 'Y':
        if (!readNumber(&p, 4, &value)) return nullptr;
        t->tm_year = value - 1900;
        break;
      case 'y':
        if (!readNumber(&p, 2, &value)) return nullptr;
        t->tm_year = value;
        break;
      case 'm':
        if (!readNumber(&p, 2, &value)) return nullptr;
        t->tm_mon = value - 1;
        break;
      case 'd':
        if (!readNumber(&p, 2, &value)) return nullptr;
        t->tm_mday = value;
        break;
      case 'H':
        if (!readNumber(&p, 2, &value)) return nullptr;
        t->tm_hour = value;
        break;
      case 'M':
        if (!readNumber(&p, 2, &value)) return nullptr;
        t->tm_min = value;
        break;
      case 'S':
        if (!readNumber(&p, 2, &value)) return nullptr;
        t->tm_sec = value;
        break;
      default:
        return nullptr;
    }
    format++;
  }
  return const_cast<char *>(p);
}

#endif // KARADIO32_4M_NOPSRAM
