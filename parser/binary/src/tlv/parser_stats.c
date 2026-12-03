#include <tlv_parser/stats.h>

void tlv_stats_init(tlv_stats_t *stats) {
    if (!stats)
        return;
    *stats = (tlv_stats_t){0};
}

void tlv_stats_update(tlv_stats_t *stats, TlvError result,
                      size_t bytes, uint64_t elapsed_ns) {
    if (!stats)
        return;

    stats->parse_time_ns += elapsed_ns;

    if (result == TLV_OK) {
        stats->frames_parsed++;
        stats->bytes_processed += bytes;
        return;
    }

    stats->frames_failed++;
    switch (result) {
    case TLV_ERR_CRC_MISMATCH:
        stats->crc_errors++;
        break;
    case TLV_ERR_NEED_MORE:
        stats->truncated_frames++;
        break;
    case TLV_ERR_INVALID_INPUT:
    case TLV_ERR_INVALID_HEAD:
    case TLV_ERR_INVALID_TAIL:
    case TLV_ERR_INVALID_VERSION:
    case TLV_ERR_INVALID_PAYLOAD_TYPE:
    case TLV_ERR_PAYLOAD_TOO_LARGE:
    case TLV_ERR_BUFFER_OVERFLOW:
    case TLV_ERR_OUT_OF_MEMORY:
    default:
        stats->invalid_frames++;
        break;
    }
}

void tlv_stats_report(const tlv_stats_t *stats, FILE *out) {
    if (!stats || !out)
        return;

    fprintf(out, "=== TLV Parser Statistics ===\n");
    fprintf(out, "Frames parsed:    %llu\n", (unsigned long long)stats->frames_parsed);
    fprintf(out, "Frames failed:    %llu\n", (unsigned long long)stats->frames_failed);
    fprintf(out, "Bytes processed:  %llu\n", (unsigned long long)stats->bytes_processed);

    if (stats->frames_parsed > 0) {
        fprintf(out, "Avg parse time:   %llu ns\n",
                (unsigned long long)(stats->parse_time_ns / stats->frames_parsed));
    }

    double throughput = tlv_stats_throughput(stats);
    if (throughput > 0.0) {
        fprintf(out, "Throughput:       %.2f MB/s\n", throughput);
    }

    fprintf(out, "Error rate:       %.2f%%\n", tlv_stats_error_rate(stats));
    fprintf(out, "CRC errors:       %llu\n", (unsigned long long)stats->crc_errors);
    fprintf(out, "Truncated frames: %llu\n", (unsigned long long)stats->truncated_frames);
    fprintf(out, "Invalid frames:   %llu\n", (unsigned long long)stats->invalid_frames);
}

double tlv_stats_throughput(const tlv_stats_t *stats) {
    if (!stats || stats->parse_time_ns == 0)
        return 0.0;

    double seconds = (double)stats->parse_time_ns / 1e9;
    double megabytes = (double)stats->bytes_processed / 1e6;
    return megabytes / seconds;
}

uint64_t tlv_stats_avg_time(const tlv_stats_t *stats) {
    if (!stats || stats->frames_parsed == 0)
        return 0;
    return stats->parse_time_ns / stats->frames_parsed;
}

double tlv_stats_error_rate(const tlv_stats_t *stats) {
    if (!stats)
        return 0.0;

    uint64_t total = stats->frames_parsed + stats->frames_failed;
    if (total == 0)
        return 0.0;

    return 100.0 * (double)stats->frames_failed / (double)total;
}
