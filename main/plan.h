// What to read and how often, as wattwatch hands it out, and the JSON of a post.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PLAN_MAX_READS 24
#define PLAN_MIN_INTERVAL_S 10

typedef struct {
    uint16_t start, count;
    uint16_t every;  // read with every n-th reading
} plan_read_t;

typedef struct {
    char id[12];  // wattwatch's name for this plan, sent back so it hands out a plan only when it changed
    uint32_t interval_ms;
    uint32_t reads;
    plan_read_t read[PLAN_MAX_READS];
} plan_t;

typedef struct {
    uint64_t seq;       // every reading up to this one is stored
    double time;        // Unix time, seconds; 0 if missing
    char firmware[32];  // a version to update to, or ""
    bool has_plan, plan_refused;  // refused: not a plan, or more than plan_valid allows
    plan_t plan;
} answer_t;

// Parses wattwatch's answer. False if it is not one. An unsafe plan (too many or too fast reads) is left out.
bool answer_parse(const char *json, answer_t *out);
bool plan_valid(const plan_t *plan);

// The answer to the open request (ask.c): 0, or a reading is wanted now, with the blocks read at least every n-th time.
uint16_t asked_parse(const char *json);

// When readings start: on the plan's grid, and in between when one is asked for. Never closer to the one before than
// PLAN_MIN_INTERVAL_S, nor than a second for each read that one took, however often someone asks.
typedef struct {
    int64_t next;     // on the grid, ms
    int64_t free_at;  // none sooner than this
} schedule_t;
uint32_t schedule_wait(const schedule_t *s, bool asked, int64_t now);        // ms until a reading may start, 0: now
bool schedule_start(schedule_t *s, uint32_t interval_ms, int64_t now);       // one starts; true if it is the grid's
void schedule_done(schedule_t *s, int64_t started, uint32_t reads);

// One reading as JSON. `payload` is blocks of {start (2), count (2), words}, big-endian. Returns the length, 0 if it
// does not fit.
size_t reading_json(char *out, size_t max, uint64_t seq, int64_t age_ms, const uint8_t *payload, size_t len);
