#include "plan.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "frame.h"

// The inverter feeds the house. Reading 26 blocks every 6 s through its Wi-Fi module once made one like it reset, so
// whatever the server asks for, a plan stays under one read a second and 10 s between readings.
bool plan_valid(const plan_t *p) {
    if (p->reads == 0 || p->reads > PLAN_MAX_READS || p->interval_ms < PLAN_MIN_INTERVAL_S * 1000 ||
        p->interval_ms > 3600 * 1000 || p->interval_ms < p->reads * 1000)
        return false;
    for (uint32_t i = 0; i < p->reads; i++) {
        const plan_read_t *r = &p->read[i];
        if (r->count == 0 || r->count > FRAME_MAX_COUNT || r->start + r->count > 0x10000 || r->every == 0) return false;
    }
    return true;
}

static bool number(const cJSON *item, double lo, double hi, double *out) {
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= lo && item->valuedouble <= hi)) return false;
    *out = item->valuedouble;
    return true;
}

static bool parse_plan(const cJSON *root, plan_t *p) {
    const cJSON *id = cJSON_GetObjectItem(root, "plan"), *reads = cJSON_GetObjectItem(root, "reads"), *item;
    double v, start, count, every;
    if (!cJSON_IsString(id) || strlen(id->valuestring) >= sizeof p->id || !cJSON_IsArray(reads) ||
        !number(cJSON_GetObjectItem(root, "interval"), 0, 3600, &v))
        return false;
    memset(p, 0, sizeof *p);
    strcpy(p->id, id->valuestring);
    p->interval_ms = (uint32_t)(v * 1000);
    cJSON_ArrayForEach(item, reads) {
        if (p->reads == PLAN_MAX_READS || cJSON_GetArraySize(item) != 3 ||
            !number(cJSON_GetArrayItem(item, 0), 0, 0xFFFF, &start) ||
            !number(cJSON_GetArrayItem(item, 1), 1, FRAME_MAX_COUNT, &count) ||
            !number(cJSON_GetArrayItem(item, 2), 1, 0xFFFF, &every))
            return false;
        p->read[p->reads++] = (plan_read_t){(uint16_t)start, (uint16_t)count, (uint16_t)every};
    }
    return plan_valid(p);
}

bool answer_parse(const char *json, answer_t *out) {
    memset(out, 0, sizeof *out);
    cJSON *root = cJSON_Parse(json);
    double seq;
    bool ok = number(cJSON_GetObjectItem(root, "seq"), 0, 9007199254740992.0, &seq);
    if (ok) {
        out->seq = (uint64_t)seq;
        number(cJSON_GetObjectItem(root, "time"), 1.7e9, 1e11, &out->time);
        const cJSON *fw = cJSON_GetObjectItem(root, "firmware");
        if (cJSON_IsString(fw) && strlen(fw->valuestring) < sizeof out->firmware) strcpy(out->firmware, fw->valuestring);
        out->has_plan = parse_plan(root, &out->plan);
        out->plan_refused = !out->has_plan && cJSON_HasObjectItem(root, "reads");
    }
    cJSON_Delete(root);
    return ok;
}

uint16_t asked_parse(const char *json) {
    cJSON *root = cJSON_Parse(json);
    double v = 0;
    number(cJSON_GetObjectItem(root, "read"), 1, 0xFFFF, &v);
    cJSON_Delete(root);
    return (uint16_t)v;
}

uint32_t schedule_wait(const schedule_t *s, bool asked, int64_t now) {
    int64_t at = asked && now < s->next ? now : s->next;
    if (at < s->free_at) at = s->free_at;
    return at > now ? (uint32_t)(at - now) : 0;
}

bool schedule_start(schedule_t *s, uint32_t interval_ms, int64_t now) {
    if (now < s->next) return false;
    // On a fixed grid, so readings do not drift apart by the time they take.
    s->next = now - s->next > interval_ms ? now + interval_ms : s->next + interval_ms;
    return true;
}

void schedule_done(schedule_t *s, int64_t started, uint32_t reads) {
    s->free_at = started + 1000 * (int64_t)(reads > PLAN_MIN_INTERVAL_S ? reads : PLAN_MIN_INTERVAL_S);
}

size_t reading_json(char *out, size_t max, uint64_t seq, int64_t age_ms, const uint8_t *payload, size_t len) {
    static const char hex[] = "0123456789ABCDEF";
    if (2 * len + 13 * (len / 6) + 80 > max) return 0;  // 13: the most a block of 6 bytes or more adds
    size_t n = snprintf(out, max, "{\"seq\":%llu,\"age\":%lld.%03d,\"blocks\":[", (unsigned long long)seq,
                       (long long)(age_ms / 1000), (int)(age_ms % 1000));
    for (size_t i = 0; i + 4 <= len;) {
        unsigned start = payload[i] << 8 | payload[i + 1], bytes = 2u * (payload[i + 2] << 8 | payload[i + 3]);
        i += 4;
        if (i + bytes > len) return 0;
        n += snprintf(out + n, max - n, "%s[%u,\"", out[n - 1] == '[' ? "" : ",", start);
        for (; bytes; bytes--, i++) {
            out[n++] = hex[payload[i] >> 4];
            out[n++] = hex[payload[i] & 15];
        }
        out[n++] = '"';
        out[n++] = ']';
    }
    out[n++] = ']';
    out[n++] = '}';
    out[n] = 0;
    return n;
}
