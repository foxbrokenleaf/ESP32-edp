/*
 * @FilePath: \epd\main\energy_parse.c
 * @Description: 电费接口的纯字符串解析实现（不依赖 ESP-IDF）。
 */
#include "energy_parse.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

/* 去掉首尾空白（XML 里的换行 / 缩进） */
static void trim_in_place(char *s)
{
    char *start = s;
    size_t len;

    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n') {
        start++;
    }
    if (start != s) {
        memmove(s, start, strlen(start) + 1);
    }
    len = strlen(s);
    while (len > 0) {
        char c = s[len - 1];

        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            break;
        }
        s[--len] = '\0';
    }
}

int ep_xml_get(const char *xml, const char *tag, char *out, size_t out_size)
{
    char open[32];
    char close[32];
    const char *p;
    const char *q;
    size_t n;

    if (xml == NULL || tag == NULL || out == NULL || out_size == 0) {
        return -1;
    }
    snprintf(open, sizeof(open), "<%s>", tag);
    snprintf(close, sizeof(close), "</%s>", tag);

    p = strstr(xml, open);
    if (p == NULL) {
        out[0] = '\0';
        return -1;
    }
    p += strlen(open);
    q = strstr(p, close);
    if (q == NULL) {
        out[0] = '\0';
        return -1;
    }
    n = (size_t)(q - p);
    if (n >= out_size) {
        n = out_size - 1;
    }
    memcpy(out, p, n);
    out[n] = '\0';
    trim_in_place(out);
    return 0;
}

int32_t ep_money_to_centi(const char *text)
{
    long whole = 0;
    long frac = 0;
    int sign = 1;
    int had_digit = 0;
    const char *p = text;

    if (text == NULL || text[0] == '\0') {
        return INT32_MIN;
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == '-') {
        sign = -1;
        p++;
    } else if (*p == '+') {
        p++;
    }
    while (*p >= '0' && *p <= '9') {
        if (whole > 20000000L) {        /* 防止溢出，正常余额到不了这个量级 */
            return INT32_MIN;
        }
        whole = whole * 10 + (*p - '0');
        had_digit = 1;
        p++;
    }
    if (*p == '.') {
        int n;

        p++;
        for (n = 0; n < 2; n++) {
            if (*p >= '0' && *p <= '9') {
                frac = frac * 10 + (*p - '0');
                had_digit = 1;
                p++;
            } else {
                frac *= 10;
            }
        }
    }
    if (!had_digit) {
        return INT32_MIN;
    }
    return (int32_t)(sign * (whole * 100 + frac));
}

void ep_format_centi(char *buf, size_t size, int32_t centi)
{
    int32_t abs_v = (centi < 0) ? -centi : centi;

    if (buf == NULL || size == 0) {
        return;
    }
    snprintf(buf, size, "%s%ld.%02ld", (centi < 0) ? "-" : "",
             (long)(abs_v / 100), (long)(abs_v % 100));
}
