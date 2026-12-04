#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace agy::core {

/// Preserves exact JSON type (integer vs string) of JSON-RPC request IDs.
using RpcId = std::variant<std::int64_t, std::string>;

struct SessionInit {
    std::string session_id;
    std::string model;
    std::string mode;
    std::string agent_name;
    std::string tier;  ///< `_meta.antigravity.tier`, e.g. "Google AI Pro".
    bool can_load_session{false};
    bool can_logout{false};
    bool embedded_context{false};
    std::vector<std::string> available_models;
    std::vector<std::string> available_modes;
};

/// Structured user content attached to an ACP `session/prompt` alongside text.
/// Used to resolve `@path` references into embedded `resource` blocks.
struct PromptResource {
    std::string uri;
    std::string mime_type{"text/plain"};
    std::string text;
};

struct ServerCommand {
    std::string name;
    std::string description;
};

struct AvailableCommandsUpdate {
    std::vector<ServerCommand> commands;
};

/// `session_info_update` metadata (ACP session title).
struct SessionInfoUpdate {
    std::string title;
};

/// One entry from a `session/list` response.
struct SessionSummary {
    std::string session_id;
    std::string title;
    std::string updated_at;
    std::string cwd;
};

/// Emitted after an `auth/logout` RPC round-trip.
struct AuthLogoutResult {
    bool ok{false};
    std::string message;
};

/// Emitted by backends that support `request_session_list()`.
struct SessionListUpdate {
    std::vector<SessionSummary> sessions;
};

struct UserPrompt {
    std::string text;
    std::optional<std::int64_t> ts_ms;
};

struct ThoughtDelta {
    std::string text;
    std::optional<std::int64_t> ts_ms;
};

struct TextDelta {
    std::string text;
    std::optional<std::int64_t> ts_ms;
};

struct ToolDiff {
    std::string path;
    std::string old_text;
    std::string new_text;
    bool has_old_text{true};
};

struct ToolStart {
    std::string tool_call_id;
    std::string title;
    std::string name;
    std::string kind{"other"};
    std::string target;
    std::string raw_input;
    std::optional<std::int64_t> ts_ms;
};

struct ToolUpdate {
    std::string tool_call_id;
    std::string status{"in_progress"};
    std::string title;
    std::string kind;
    std::string target;
    std::string output_text;
    bool replace_output{false};
    std::vector<ToolDiff> diffs;
};

struct ToolDone {
    std::string tool_call_id;
    std::string status{"completed"};
    std::string title;
    std::string kind;
    std::string target;
    std::string output_text;
    bool has_output{false};
    std::vector<ToolDiff> diffs;
    std::string error_message;
};

struct PlanEntry {
    std::string content;
    std::string priority;
    std::string status;
};

struct PlanUpdate {
    std::vector<PlanEntry> entries;
};

struct UsageInfo {
    std::int64_t input_tokens{0};
    std::int64_t output_tokens{0};
    std::int64_t thinking_tokens{0};
    std::int64_t cache_read_tokens{0};
    std::int64_t total_tokens{0};
    std::int64_t context_used{0};
    std::int64_t context_size{0};
    double cost_amount{0.0};
    std::string cost_currency;
    bool has_token_breakdown{false};
    bool has_context_usage{false};
};

struct UsageUpdate {
    UsageInfo usage;
};

struct PermissionOption {
    std::string option_id;
    std::string name;
    std::string kind;
};

struct PermissionRequest {
    RpcId rpc_id{std::int64_t{0}};
    std::string tool_call_id;
    std::string tool_title;
    std::string tool_kind;
    std::string preview;
    std::vector<ToolDiff> diffs;
    std::vector<PermissionOption> options;
};

struct TurnComplete {
    std::string stop_reason{"end_turn"};
    std::int64_t elapsed_ms{0};
    std::optional<UsageInfo> usage;
    std::string model;
    std::string error_message;
    std::optional<std::int64_t> ts_ms;
    /// False when the turn completed but a steered prompt is still in flight.
    bool final{true};
};

struct AuthRequired {
    std::string message;
};

struct ProtocolWarning {
    std::string message;
};

struct BackendExited {
    int exit_code{0};
    int signal_num{0};
    bool normal_eof{false};
    std::string reason;
};

struct SessionError {
    std::string message;
    int code{0};
};

using UiEvent = std::variant<
    SessionInit,
    SessionInfoUpdate,
    SessionListUpdate,
    AvailableCommandsUpdate,
    UserPrompt,
    ThoughtDelta,
    TextDelta,
    ToolStart,
    ToolUpdate,
    ToolDone,
    PlanUpdate,
    UsageUpdate,
    PermissionRequest,
    TurnComplete,
    AuthRequired,
    AuthLogoutResult,
    ProtocolWarning,
    BackendExited,
    SessionError>;

}  // namespace agy::core
