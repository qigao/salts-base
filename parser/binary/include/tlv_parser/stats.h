#ifndef TLV_PARSER_STATS_H
#define TLV_PARSER_STATS_H

#include <tlv_parser/error.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t frames_parsed;
    uint64_t frames_failed;
    uint64_t bytes_processed;
    uint64_t parse_time_ns;
    uint64_t crc_errors;
    uint64_t truncated_frames;
    uint64_t invalid_frames;
} tlv_stats_t;

void     tlv_stats_init(tlv_stats_t *stats);
void     tlv_stats_update(tlv_stats_t *stats, TlvError result,
                          size_t bytes, uint64_t elapsed_ns);
void     tlv_stats_report(const tlv_stats_t *stats, FILE *out);
double   tlv_stats_throughput(const tlv_stats_t *stats);
uint64_t tlv_stats_avg_time(const tlv_stats_t *stats);
double   tlv_stats_error_rate(const tlv_stats_t *stats);

#ifdef __cplusplus
}
#endif

#endif /* TLV_PARSER_STATS_H */
