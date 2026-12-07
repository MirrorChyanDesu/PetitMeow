#pragma once

#include <filesystem>
#include <istream>
#include <ostream>
#include <string>

#include "petit/coord_mapper.hpp"
#include "petit/json_lite.hpp"

namespace petit {

// 离线视觉探针 CLI 退出码（严格对齐冻结契约 mcp_ai_contract.md §3.2）。
inline constexpr int kProbeExitOk = 0;
inline constexpr int kProbeExitInvalidRequest = 2;
inline constexpr int kProbeExitIoError = 3;
inline constexpr int kProbeExitInternalError = 4;

struct ProbeOptions {
    std::filesystem::path default_pi_root;
    std::filesystem::path default_overrides_dir;
    Insets safe_insets{};
};

struct ProbeResponse {
    int exit_code = kProbeExitOk;
    JsonValue body = JsonValue::object();
};

// 执行单条已解析的探针 JSON 请求（纯离线，仅依赖 petit_core，零 socket/RPC）。
ProbeResponse run_probe_request(const JsonValue& req, const ProbeOptions& opts = {});

// CLI 入口：`libpetit_agent.so --probe <request_json_path_or_-> [--pi-root <dir>] [--overrides-dir <dir>]`
// 必须在调用 MaaAgentServerStartUp 之前分支进入；始终向 out 输出单行 UTF-8 JSON。
int run_probe_cli(int argc, char** argv);
int run_probe_cli(int argc, char** argv, std::istream& in, std::ostream& out);

} // namespace petit
