#ifndef LOGOS_OPENMETRICS_UI_CLIENT_IFACE_HPP
#define LOGOS_OPENMETRICS_UI_CLIENT_IFACE_HPP

#include "openmetrics_parser.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace openmetrics_ui_backend {

struct ClientError {
    std::string code;
    std::string detail;
};

template <class T>
struct ClientResult {
    bool ok = false;
    T value{};
    ClientError error{};

    static ClientResult success(T v) {
        ClientResult r;
        r.ok = true;
        r.value = std::move(v);
        return r;
    }

    static ClientResult failure(std::string code, std::string detail = {}) {
        ClientResult r;
        r.ok = false;
        r.error.code = std::move(code);
        r.error.detail = std::move(detail);
        return r;
    }
};

struct Unit {};

struct TargetInfo {
    std::string name;
    std::string label;
    bool rendered_text = false;  // false = "data", true = "text"
};

struct ExporterStartInfo {
    std::string listen_host;
    std::uint16_t port = 0;
};

struct ExporterInfo {
    bool running = false;
    std::string listen_host;
    std::uint16_t port = 0;
    std::vector<TargetInfo> targets;
};

struct CollectedMetric {
    std::string name;
    std::string kind;
    std::string help;
    std::string value;
    std::vector<ParsedLabel> labels;
};

class IOpenmetricsClient {
public:
    virtual ~IOpenmetricsClient() = default;

    // `openmetrics_module` v1 contract
    virtual ClientResult<ExporterStartInfo> start_exporter() = 0;
    virtual ClientResult<Unit> stop_exporter() = 0;
    virtual ClientResult<ExporterInfo> get_info() = 0;
    virtual ClientResult<std::string> scrape() = 0;

    // Direct `lcn.metrics_source` contract on authorized target providers
    virtual ClientResult<std::vector<CollectedMetric>> collect_target_data(const std::string& target_name) = 0;
    virtual ClientResult<std::string> collect_target_text(const std::string& target_name) = 0;
};

}  // namespace openmetrics_ui_backend

#endif  // LOGOS_OPENMETRICS_UI_CLIENT_IFACE_HPP
