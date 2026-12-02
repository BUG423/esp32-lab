#include "modem_parse.h"
#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static const char *next_line(const char *text, char *line, size_t capacity)
{
    if (!text || !*text) return NULL;
    const char *end = strpbrk(text, "\r\n");
    if (!end) return NULL;
    size_t length = (size_t)(end - text);
    if (length >= capacity) length = 0; /* Ignore overlong data/echo lines. */
    memcpy(line, text, length);
    line[length] = 0;
    do { ++end; } while (*end == '\r' || *end == '\n');
    return end;
}

int ml_at_terminal_result(const char *reply)
{
    char line[256];
    int result = 0;
    while ((reply = next_line(reply, line, sizeof(line))) != NULL) {
        if (!strcmp(line, "ERROR") || !strcmp(line, "4") ||
            !strncmp(line, "+CME ERROR:", 11) || !strncmp(line, "+CMS ERROR:", 11)) return -1;
        if (!strcmp(line, "OK") || !strcmp(line, "0")) result = 1;
    }
    return result;
}

int ml_at_registration_status(const char *reply)
{
    char line[256];
    int status = -1;
    while ((reply = next_line(reply, line, sizeof(line))) != NULL) {
        if (strncmp(line, "+CEREG:", 7)) continue;
        int first = -1, second = -1, consumed = 0;
        if (sscanf(line + 7, " %d , %d%n", &first, &second, &consumed) == 2 &&
            consumed > 0 && (line[7 + consumed] == 0 || line[7 + consumed] == ',') &&
            first >= 0 && first <= 5 && second >= 0 && second <= 10) {
            status = second; /* Query response: <reporting mode>,<stat>. */
        } else {
            consumed = 0;
            if (sscanf(line + 7, " %d%n", &first, &consumed) != 1 || consumed <= 0) continue;
            const char *tail = line + 7 + consumed;
            /* URC: <stat> or <stat>,"TAC",... ; ignore malformed numbers. */
            if ((*tail == 0 || (*tail == ',' && (tail[1] == '"' || tail[1] == ','))) &&
                first >= 0 && first <= 10) status = first;
        }
    }
    return status;
}

bool ml_at_mqtt_puback(const char *reply, int session)
{
    char line[256];
    int submitted_mid = -1;
    /* Match both the session and the packet id from this publish command. */
    const char *cursor = reply;
    while ((cursor = next_line(cursor, line, sizeof(line))) != NULL) {
        int current = -1, mid = -1, bytes = -1;
        if (sscanf(line, "+MQTTPUB: %d,%d,%d", &current, &mid, &bytes) == 3 &&
            current == session && mid >= 1 && mid <= 65535 && bytes >= 0) submitted_mid = mid;
    }
    if (submitted_mid < 0) return false;
    cursor = reply;
    while ((cursor = next_line(cursor, line, sizeof(line))) != NULL) {
        int current = -1, mid = -1, duplicate = -1;
        if (sscanf(line, "+MQTTURC: \"puback\",%d,%d,%d", &current, &mid, &duplicate) == 3 &&
            current == session && mid == submitted_mid && (duplicate == 0 || duplicate == 1)) return true;
    }
    return false;
}
