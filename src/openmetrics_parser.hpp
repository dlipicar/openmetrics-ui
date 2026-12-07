#ifndef LOGOS_OPENMETRICS_UI_PARSER_HPP
#define LOGOS_OPENMETRICS_UI_PARSER_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace openmetrics_ui_backend {

struct ParsedLabel {
    std::string name;
    std::string value;
};

struct ParsedSample {
    std::string series_id;     // Canonical `name{k="v",...}` (bounded <= 256 bytes)
    std::string name;          // Sample metric name (e.g. `http_requests_total` or `req_duration_bucket`)
    std::string family_name;   // Base family name (for HELP/TYPE inheritance on `_total`/`_bucket`/`_sum`/`_count`)
    std::string module_label;  // Value of `module="..."` label when present
    std::string kind;          // "counter" | "gauge" | "histogram" | "gaugehistogram" | "summary" | "info" | "stateset" | "unknown"
    std::string help;
    std::string labels_text;   // Deterministic `k="v", ...` string
    std::string value_text;    // Raw validated numeric text (or NaN / +Inf / -Inf)
    std::vector<ParsedLabel> labels;
    std::optional<std::uint64_t> timestamp_ms;
};

struct ParseResult {
    std::vector<ParsedSample> samples;
    std::size_t malformed_lines = 0;
    bool saw_eof = false;
};

// Parses Prometheus / OpenMetrics 1.0.0 exposition text into structured samples.
// Handles `# HELP`, `# TYPE`, `# UNIT`, `# EOF`, comments, quoted label escaping
// (`\"`, `\\`, `\n`), histograms (`_bucket`, `_sum`, `_count`), summaries, counters
// (`_total`, `_created`), gauges, optional timestamps, and exemplars (`# { ... }`).
ParseResult parse_openmetrics_text(std::string_view text);

// Builds deterministic `series_id` (`name{k1="v1",k2="v2"}`) and `labels_text`.
std::pair<std::string, std::string> format_series_identity(std::string_view name,
                                                           const std::vector<ParsedLabel>& labels);

}  // namespace openmetrics_ui_backend

#endif  // LOGOS_OPENMETRICS_UI_PARSER_HPP
