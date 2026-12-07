#include "openmetrics_parser.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <unordered_map>

namespace openmetrics_ui_backend {

namespace {

std::string_view trim_sv(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool is_metric_name_start(unsigned char c) noexcept {
    return std::isalpha(c) || c == '_' || c == ':';
}

bool is_metric_name_char(unsigned char c) noexcept {
    return std::isalnum(c) || c == '_' || c == ':';
}

bool is_label_name_start(unsigned char c) noexcept {
    return std::isalpha(c) || c == '_';
}

bool is_label_name_char(unsigned char c) noexcept {
    return std::isalnum(c) || c == '_';
}

std::string unescape_help(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            const char nxt = raw[i + 1];
            if (nxt == 'n') {
                out.push_back('\n');
                ++i;
                continue;
            }
            if (nxt == '\\') {
                out.push_back('\\');
                ++i;
                continue;
            }
        }
        out.push_back(raw[i]);
    }
    return out;
}

std::string normalize_kind(std::string_view raw) {
    std::string lower;
    lower.reserve(raw.size());
    for (unsigned char c : raw) lower.push_back(static_cast<char>(std::tolower(c)));
    if (lower == "counter" || lower == "gauge" || lower == "histogram" || lower == "gaugehistogram" ||
        lower == "summary" || lower == "info" || lower == "stateset" || lower == "unknown") {
        return lower;
    }
    if (lower == "untyped") return "unknown";
    return "unknown";
}

bool is_valid_numeric_token(std::string_view tok) noexcept {
    if (tok.empty() || tok.size() > 64u) return false;
    if (tok == "NaN" || tok == "+Inf" || tok == "-Inf" || tok == "Inf" || tok == "nan" || tok == "+inf" ||
        tok == "-inf") {
        return true;
    }
    std::string copy(tok);
    char* end = nullptr;
    const double val = std::strtod(copy.c_str(), &end);
    (void)val;
    return end != copy.c_str() && *end == '\0';
}

std::string strip_family_suffix(std::string_view name) {
    static constexpr std::string_view kSuffixes[] = {
        "_bucket", "_sum", "_count", "_total", "_created", "_gcount", "_gsum", "_info",
    };
    for (std::string_view suf : kSuffixes) {
        if (name.size() > suf.size() && name.ends_with(suf)) {
            return std::string(name.substr(0, name.size() - suf.size()));
        }
    }
    return std::string(name);
}

std::string escape_label_value(std::string_view val) {
    std::string out;
    out.reserve(val.size());
    for (char c : val) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '"') {
            out += "\\\"";
        } else if (c == '\n') {
            out += "\\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

}  // namespace

std::pair<std::string, std::string> format_series_identity(std::string_view name,
                                                           const std::vector<ParsedLabel>& labels) {
    std::vector<ParsedLabel> sorted = labels;
    std::sort(sorted.begin(), sorted.end(), [](const ParsedLabel& a, const ParsedLabel& b) {
        if (a.name != b.name) return a.name < b.name;
        return a.value < b.value;
    });

    std::string labels_text;
    for (std::size_t i = 0; i < sorted.size(); ++i) {
        if (i > 0) labels_text += ", ";
        labels_text += sorted[i].name;
        labels_text += "=\"";
        labels_text += escape_label_value(sorted[i].value);
        labels_text += "\"";
    }

    std::string series_id(name);
    if (!sorted.empty()) {
        series_id += "{";
        for (std::size_t i = 0; i < sorted.size(); ++i) {
            if (i > 0) series_id += ",";
            series_id += sorted[i].name;
            series_id += "=\"";
            series_id += escape_label_value(sorted[i].value);
            series_id += "\"";
        }
        series_id += "}";
    }
    if (series_id.size() > 256u) series_id.resize(256u);
    if (labels_text.size() > 512u) labels_text.resize(512u);
    return {std::move(series_id), std::move(labels_text)};
}

ParseResult parse_openmetrics_text(std::string_view text) {
    ParseResult result;
    std::unordered_map<std::string, std::string> help_by_family;
    std::unordered_map<std::string, std::string> type_by_family;

    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view raw_line =
            (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;

        const std::string_view line = trim_sv(raw_line);
        if (line.empty()) continue;

        if (line.front() == '#') {
            if (line == "# EOF" || line.starts_with("# EOF ")) {
                result.saw_eof = true;
                break;
            }
            if (line.starts_with("# HELP ")) {
                std::string_view rest = trim_sv(line.substr(7));
                const std::size_t sp = rest.find_first_of(" \t");
                if (sp != std::string_view::npos) {
                    const std::string fam(rest.substr(0, sp));
                    const std::string help = unescape_help(trim_sv(rest.substr(sp + 1)));
                    help_by_family[fam] = help;
                }
            } else if (line.starts_with("# TYPE ")) {
                std::string_view rest = trim_sv(line.substr(7));
                const std::size_t sp = rest.find_first_of(" \t");
                if (sp != std::string_view::npos) {
                    const std::string fam(rest.substr(0, sp));
                    const std::string kind = normalize_kind(trim_sv(rest.substr(sp + 1)));
                    type_by_family[fam] = kind;
                }
            }
            continue;
        }

        // Parse metric name
        std::size_t i = 0;
        if (!is_metric_name_start(static_cast<unsigned char>(line[i]))) {
            ++result.malformed_lines;
            continue;
        }
        while (i < line.size() && is_metric_name_char(static_cast<unsigned char>(line[i]))) {
            ++i;
        }
        const std::string metric_name(line.substr(0, i));

        // Optional labels `{k="v",...}`
        std::vector<ParsedLabel> labels;
        bool bad_line = false;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        if (i < line.size() && line[i] == '{') {
            ++i;
            while (i < line.size()) {
                while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
                if (i < line.size() && line[i] == '}') {
                    ++i;
                    break;
                }
                const std::size_t kstart = i;
                if (i >= line.size() || !is_label_name_start(static_cast<unsigned char>(line[i]))) {
                    bad_line = true;
                    break;
                }
                while (i < line.size() && is_label_name_char(static_cast<unsigned char>(line[i]))) ++i;
                const std::string key(line.substr(kstart, i - kstart));

                while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
                if (i >= line.size() || line[i] != '=') {
                    bad_line = true;
                    break;
                }
                ++i;
                while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
                if (i >= line.size() || line[i] != '"') {
                    bad_line = true;
                    break;
                }
                ++i;
                std::string val;
                bool closed = false;
                while (i < line.size()) {
                    const char c = line[i++];
                    if (c == '\\') {
                        if (i >= line.size()) {
                            bad_line = true;
                            break;
                        }
                        const char esc = line[i++];
                        if (esc == 'n') {
                            val.push_back('\n');
                        } else if (esc == '"') {
                            val.push_back('"');
                        } else if (esc == '\\') {
                            val.push_back('\\');
                        } else {
                            val.push_back(esc);
                        }
                    } else if (c == '"') {
                        closed = true;
                        break;
                    } else {
                        val.push_back(c);
                    }
                }
                if (bad_line || !closed) {
                    bad_line = true;
                    break;
                }
                labels.push_back({key, std::move(val)});
                while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
                if (i < line.size() && line[i] == ',') {
                    ++i;
                    continue;
                }
                if (i < line.size() && line[i] == '}') {
                    ++i;
                    break;
                }
                bad_line = true;
                break;
            }
        }
        if (bad_line) {
            ++result.malformed_lines;
            continue;
        }

        // Value (and optional timestamp / exemplar)
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        if (i >= line.size()) {
            ++result.malformed_lines;
            continue;
        }
        const std::size_t vstart = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t' && line[i] != '#') ++i;
        const std::string_view value_sv = line.substr(vstart, i - vstart);
        if (!is_valid_numeric_token(value_sv)) {
            ++result.malformed_lines;
            continue;
        }

        std::optional<std::uint64_t> ts_ms;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        if (i < line.size() && line[i] != '#') {
            const std::size_t tstart = i;
            while (i < line.size() && line[i] != ' ' && line[i] != '\t' && line[i] != '#') ++i;
            std::string ts_str(line.substr(tstart, i - tstart));
            char* end = nullptr;
            const double ts_val = std::strtod(ts_str.c_str(), &end);
            if (end != ts_str.c_str() && *end == '\0' && std::isfinite(ts_val) && ts_val >= 0.0) {
                // OpenMetrics timestamps are seconds (float); Prometheus text timestamps are ms (> 1e11).
                if (ts_val > 1e11) {
                    ts_ms = static_cast<std::uint64_t>(ts_val);
                } else {
                    ts_ms = static_cast<std::uint64_t>(ts_val * 1000.0);
                }
            }
        }

        ParsedSample sample;
        sample.name = metric_name;
        sample.family_name = metric_name;
        if (!type_by_family.contains(sample.family_name) && !help_by_family.contains(sample.family_name)) {
            const std::string base = strip_family_suffix(metric_name);
            if (type_by_family.contains(base) || help_by_family.contains(base)) {
                sample.family_name = base;
            }
        }
        if (auto it = type_by_family.find(sample.family_name); it != type_by_family.end()) {
            sample.kind = it->second;
        } else {
            sample.kind = "unknown";
        }
        if (auto it = help_by_family.find(sample.family_name); it != help_by_family.end()) {
            sample.help = it->second;
        }
        for (const auto& lbl : labels) {
            if (lbl.name == "module") {
                sample.module_label = lbl.value;
                break;
            }
        }
        sample.value_text = std::string(value_sv);
        sample.labels = std::move(labels);
        sample.timestamp_ms = ts_ms;

        auto [sid, ltxt] = format_series_identity(sample.name, sample.labels);
        sample.series_id = std::move(sid);
        sample.labels_text = std::move(ltxt);
        result.samples.push_back(std::move(sample));
    }

    return result;
}

}  // namespace openmetrics_ui_backend
