#include "acp_backend.hpp"

#include <poll.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <nlohmann/json.hpp>
#include <unordered_map>

#include "jsonrpc_framer.hpp"
#include "process_pipe.hpp"

namespace agy::transport {

namespace {

using nlohmann::json;

std::optional<core::RpcId> parse_rpc_id(const json& id_val) {
    if (id_val.is_string()) {
        return core::RpcId{id_val.get<std::string>()};
    }
    if ((id_val.is_number_integer() || id_val.is_number_unsigned()) && !id_val.is_boolean()) {
        return core::RpcId{id_val.get<std::int64_t>()};
    }
    return std::nullopt;
}

json rpc_id_to_json(const core::RpcId& id) {
    return std::visit([](const auto& v) -> json { return json(v); }, id);
}

void append_unique_model(std::vector<std::string>& models, std::string slug) {
    if (slug.empty()) {
        return;
    }
    if (std::find(models.begin(), models.end(), slug) == models.end()) {
        models.push_back(std::move(slug));
    }
}

/// Collects ACP `availableModels` entries (string slugs or `{id, modelId,
/// value, model}` objects). Handles a nested `models` object with a
/// `currentModelId`; never overrides an already selected model.
void collect_model_catalogue(
    const json& node,
    std::vector<std::string>& models,
    std::string& current_model) {
    if (node.is_array()) {
        for (const auto& entry : node) {
            std::string slug;
            if (entry.is_string()) {
                slug = entry.get<std::string>();
            } else if (entry.is_object()) {
                for (const char* key : {"value", "id", "modelId", "model"}) {
                    if (entry.contains(key) && entry[key].is_string()) {
                        slug = entry[key].get<std::string>();
                        break;
                    }
                }
            }
            append_unique_model(models, std::move(slug));
        }
        return;
    }
    if (!node.is_object()) {
        return;
    }
    if (current_model.empty()) {
        for (const char* key : {"currentModelId", "currentModel", "selectedModel"}) {
            if (node.contains(key) && node[key].is_string()) {
                current_model = node[key].get<std::string>();
                break;
            }
        }
    }
    if (node.contains("availableModels")) {
        collect_model_catalogue(node["availableModels"], models, current_model);
    }
}

std::string extract_text_content(const json& obj) {
    if (obj.is_string()) {
        return obj.get<std::string>();
    }
    if (!obj.is_object()) {
        return {};
    }
    if (obj.contains("content") && obj["content"].is_object()) {
        const auto& c = obj["content"];
        if (c.contains("text") && c["text"].is_string()) {
            return c["text"].get<std::string>();
        }
    }
    if (obj.contains("content") && obj["content"].is_array()) {
        std::string out;
        for (const auto& blk : obj["content"]) {
            if (blk.is_object() && blk.contains("text") && blk["text"].is_string()) {
                out += blk["text"].get<std::string>();
            }
        }
        return out;
    }
    if (obj.contains("text") && obj["text"].is_string()) {
        return obj["text"].get<std::string>();
    }
    return {};
}

std::string extract_target_from_update(const json& u) {    if (u.contains("locations") && u["locations"].is_array() && !u["locations"].empty()) {
        const auto& loc = u["locations"][0];
        if (loc.is_object() && loc.contains("path") && loc["path"].is_string()) {
            return loc["path"].get<std::string>();
        }
    }
    if (u.contains("rawInput") && u["rawInput"].is_object()) {
        const auto& ri = u["rawInput"];
        for (const char* k : {"path", "file_path", "TargetFile", "AbsolutePath",
                              "CommandLine", "command", "cmd", "query", "pattern", "url"}) {
            if (ri.contains(k) && ri[k].is_string()) {
                return ri[k].get<std::string>();
            }
        }
    }
    return {};
}

void extract_tool_content_and_diffs(
    const json& content_arr,
    std::string& text_out,
    std::vector<core::ToolDiff>& diffs_out) {
    if (!content_arr.is_array()) {
        return;
    }
    for (const auto& item : content_arr) {
        if (!item.is_object()) {
            continue;
        }
        const std::string type = item.value("type", "");
        if (type == "diff") {
            core::ToolDiff diff;
            diff.path = item.value("path", "");
            if (item.contains("oldText") && item["oldText"].is_string()) {
                diff.old_text = item["oldText"].get<std::string>();
                diff.has_old_text = true;
            } else {
                diff.has_old_text = false;
            }
            diff.new_text = item.value("newText", "");
            diffs_out.push_back(std::move(diff));
        } else if (type == "content" && item.contains("content") && item["content"].is_object()) {
            const auto& inner = item["content"];
            if (inner.contains("text") && inner["text"].is_string()) {
                text_out += inner["text"].get<std::string>();
            }
        } else if (type == "text" && item.contains("text") && item["text"].is_string()) {
            text_out += item["text"].get<std::string>();
        }
    }
}

std::string extract_raw_output_text(const json& raw_out) {
    if (raw_out.is_string()) {
        return raw_out.get<std::string>();
    }
    if (raw_out.is_object()) {
        std::string combined;
        for (const char* k : {"output", "stdout", "text", "content"}) {
            if (raw_out.contains(k) && raw_out[k].is_string()) {
                combined += raw_out[k].get<std::string>();
            }
        }
        if (raw_out.contains("stderr") && raw_out["stderr"].is_string()) {
            if (!combined.empty() && combined.back() != '\n') {
                combined.push_back('\n');
            }
            combined += raw_out["stderr"].get<std::string>();
        }
        if (!combined.empty()) {
            return combined;
        }
        return raw_out.dump();
    }
    if (!raw_out.is_null()) {
        return raw_out.dump();
    }
    return {};
}

core::UsageInfo parse_usage_obj(const json& u) {    core::UsageInfo info;
    auto read_i64 = [&](const char* a, const char* b) -> std::optional<std::int64_t> {
        if (u.contains(a) && u[a].is_number_integer()) return u[a].get<std::int64_t>();
        if (b != nullptr && u.contains(b) && u[b].is_number_integer()) return u[b].get<std::int64_t>();
        return std::nullopt;
    };
    if (auto v = read_i64("input_tokens", "inputTokens")) {
        info.input_tokens = *v;
        info.has_token_breakdown = true;
    }
    if (auto v = read_i64("output_tokens", "outputTokens")) {
        info.output_tokens = *v;
        info.has_token_breakdown = true;
    }
    if (auto v = read_i64("thinking_tokens", "thinkingTokens")) {
        info.thinking_tokens = *v;
        info.has_token_breakdown = true;
    } else if (u.contains("thoughtTokens") && u["thoughtTokens"].is_number_integer()) {
        info.thinking_tokens = u["thoughtTokens"].get<std::int64_t>();
        info.has_token_breakdown = true;
    }
    if (auto v = read_i64("cache_read_tokens", "cachedReadTokens")) {
        info.cache_read_tokens = *v;
        info.has_token_breakdown = true;
    } else if (auto v2 = read_i64("cacheReadTokens", nullptr)) {
        info.cache_read_tokens = *v2;
        info.has_token_breakdown = true;
    }
    if (auto v = read_i64("total_tokens", "totalTokens")) {
        info.total_tokens = *v;
    }
    if (auto v = read_i64("used", nullptr)) {
        info.context_used = *v;
        info.has_context_usage = true;
    }
    if (auto v = read_i64("size", nullptr)) {
        info.context_size = *v;
        info.has_context_usage = true;
    }
    if (u.contains("cost") && u["cost"].is_object()) {
        info.cost_amount = u["cost"].value("amount", 0.0);
        info.cost_currency = u["cost"].value("currency", "");
    }
    return info;
}

}  // namespace

std::string extract_antigravity_tier(const nlohmann::json& root) {
    if (!root.is_object() || !root.contains("_meta") || !root["_meta"].is_object()) {
        return {};
    }
    const auto& meta = root["_meta"];
    const nlohmann::json* scope = nullptr;
    if (meta.contains("antigravity") && meta["antigravity"].is_object()) {
        scope = &meta["antigravity"];
    } else {
        scope = &meta;
    }
    for (const char* key : {"tier", "subscriptionTier", "plan", "subscription"}) {
        if (scope->contains(key) && (*scope)[key].is_string()) {
            const std::string value = (*scope)[key].get<std::string>();
            if (!value.empty()) {
                return value;
            }
        }
    }
    return {};
}

bool result_advertises_logout(const nlohmann::json& root) {
    const nlohmann::json* methods = nullptr;
    if (root.is_object() && root.contains("authMethods") &&
        root["authMethods"].is_array()) {
        methods = &root["authMethods"];
    } else if (root.is_object() && root.contains("_meta") &&
               root["_meta"].is_object() &&
               root["_meta"].contains("antigravity") &&
               root["_meta"]["antigravity"].is_object() &&
               root["_meta"]["antigravity"].contains("authMethods") &&
               root["_meta"]["antigravity"]["authMethods"].is_array()) {
        methods = &root["_meta"]["antigravity"]["authMethods"];
    }
    if (methods == nullptr) {
        return false;
    }
    for (const auto& entry : *methods) {
        std::string id;
        if (entry.is_string()) {
            id = entry.get<std::string>();
        } else if (entry.is_object()) {
            id = entry.value("id", entry.value("name", std::string{}));
        }
        if (id.find("logout") != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool result_supports_embedded_context(const nlohmann::json& root) {
    if (!root.is_object() || !root.contains("agentCapabilities") ||
        !root["agentCapabilities"].is_object()) {
        return false;
    }
    const auto& caps = root["agentCapabilities"];
    if (caps.contains("promptCapabilities") &&
        caps["promptCapabilities"].is_object()) {
        const auto& prompt_caps = caps["promptCapabilities"];
        if (prompt_caps.value("embeddedContext", false) ||
            prompt_caps.value("embedded_context", false)) {
            return true;
        }
    }
    return caps.value("embeddedContext", false) ||
           caps.value("embedded_context", false);
}

AcpConfigIds discover_acp_config_ids(std::string_view session_result_json) {
    AcpConfigIds ids;
    const json root =
        json::parse(session_result_json.begin(), session_result_json.end(), nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return ids;
    }
    const json* options = nullptr;
    if (root.contains("configOptions") && root["configOptions"].is_array()) {
        options = &root["configOptions"];
    } else if (root.contains("result") && root["result"].is_object() &&
               root["result"].contains("configOptions") &&
               root["result"]["configOptions"].is_array()) {
        options = &root["result"]["configOptions"];
    }
    if (options == nullptr) {
        return ids;
    }
    for (const auto& co : *options) {
        if (!co.is_object()) continue;
        const std::string category = co.value("category", "");
        const std::string id = co.value("id", "");
        if (category == "model" || id == "model") {
            ids.model = id;
        } else if (category == "mode" || id == "mode") {
            ids.mode = id;
        } else if (category == "thought_level" || category == "thinking_level" ||
                   category == "effort" || category == "reasoning_effort" ||
                   id == "thought_level" || id == "thinking_level" || id == "effort" ||
                   id == "reasoning_effort") {
            ids.effort = id;
        }
    }
    return ids;
}

struct AcpNormalizer::Impl {
    struct ToolState {
        std::string title;
        std::string name;
        std::string kind{"other"};
        std::string target;
        std::string output_text;
        bool has_output{false};
        std::vector<core::ToolDiff> diffs;
    };

    std::optional<std::int64_t> active_prompt_id;
    std::string active_model;
    std::unordered_map<std::string, ToolState> tools;
};

AcpNormalizer::AcpNormalizer() : impl_(std::make_unique<Impl>()) {}
AcpNormalizer::~AcpNormalizer() = default;
AcpNormalizer::AcpNormalizer(AcpNormalizer&&) noexcept = default;
AcpNormalizer& AcpNormalizer::operator=(AcpNormalizer&&) noexcept = default;

void AcpNormalizer::set_active_prompt_id(std::optional<std::int64_t> id) noexcept {
    impl_->active_prompt_id = id;
}

void AcpNormalizer::set_active_model(std::string model) {
    impl_->active_model = std::move(model);
}

std::vector<core::UiEvent> AcpNormalizer::normalize_line(
    std::string_view json_line,
    std::int64_t elapsed_ms) {
    std::vector<core::UiEvent> out;
    const json msg = json::parse(json_line.begin(), json_line.end(), nullptr, false);
    if (msg.is_discarded() || !msg.is_object()) {
        out.emplace_back(core::ProtocolWarning{"Invalid JSON message in ACP normalizer"});
        return out;
    }

    // 1. JSON-RPC Error
    if (msg.contains("error") && msg["error"].is_object()) {
        const auto& err = msg["error"];
        const int code = err.value("code", 0);
        const std::string errmsg = err.value("message", "Unknown ACP error");
        if (code == -32000) {
            out.emplace_back(core::AuthRequired{
                "Authentication required. Run 'agy acp --login' or export GEMINI_API_KEY."});
            return out;
        }
        if (impl_->active_prompt_id.has_value() && msg.contains("id") &&
            msg["id"].is_number_integer() &&
            msg["id"].get<std::int64_t>() == *impl_->active_prompt_id) {
            core::TurnComplete tc;
            tc.stop_reason = "error";
            tc.elapsed_ms = elapsed_ms;
            tc.model = impl_->active_model;
            tc.error_message = errmsg;
            impl_->active_prompt_id.reset();
            out.emplace_back(std::move(tc));
        } else {
            out.emplace_back(core::SessionError{errmsg, code});
        }
        return out;
    }

    // 2. JSON-RPC Result (e.g. session/prompt completion)
    if (!msg.contains("method") && msg.contains("result") && msg.contains("id")) {
        const auto& res = msg["result"];
        if (res.is_object() &&
            ((impl_->active_prompt_id.has_value() && msg["id"].is_number_integer() &&
              msg["id"].get<std::int64_t>() == *impl_->active_prompt_id) ||
             res.contains("stopReason"))) {
            core::TurnComplete tc;
            tc.stop_reason = res.value("stopReason", "end_turn");
            tc.elapsed_ms = elapsed_ms;
            tc.model = impl_->active_model;
            if (res.contains("usage") && res["usage"].is_object()) {
                tc.usage = parse_usage_obj(res["usage"]);
            }
            impl_->active_prompt_id.reset();
            impl_->tools.clear();
            out.emplace_back(std::move(tc));
        }
        return out;
    }

    const std::string method = msg.value("method", "");

    // 3. Agent->Client Request: session/request_permission
    if (method == "session/request_permission" && msg.contains("id")) {
        const auto rpc_id = parse_rpc_id(msg["id"]);
        if (!rpc_id.has_value()) {
            out.emplace_back(core::ProtocolWarning{"Unsupported permission request id type"});
            return out;
        }
        const json params = msg.value("params", json::object());
        const json tc = params.value("toolCall", json::object());

        core::PermissionRequest req;
        req.rpc_id = *rpc_id;
        req.tool_call_id = tc.value("toolCallId", "");
        req.tool_title = tc.value("title", "Tool execution");
        req.tool_kind = tc.value("kind", "other");

        std::string preview;
        if (tc.contains("content") && tc["content"].is_array()) {
            extract_tool_content_and_diffs(tc["content"], preview, req.diffs);
        }
        if (preview.empty() && tc.contains("rawInput") && !tc["rawInput"].is_null()) {
            if (tc["rawInput"].is_string()) {
                preview = tc["rawInput"].get<std::string>();
            } else {
                preview = tc["rawInput"].dump(2);
            }
        }
        if (preview.empty()) {
            preview = extract_target_from_update(tc);
        }
        req.preview = std::move(preview);

        if (params.contains("options") && params["options"].is_array()) {
            for (const auto& opt : params["options"]) {
                if (!opt.is_object()) continue;
                core::PermissionOption po;
                po.option_id = opt.value("optionId", "");
                po.name = opt.value("name", po.option_id);
                po.kind = opt.value("kind", "");
                req.options.push_back(std::move(po));
            }
        }
        out.emplace_back(std::move(req));
        return out;
    }

    // 4. Agent->Client Notification: session/update
    if (method == "session/update") {
        const json params = msg.value("params", json::object());
        if (!params.contains("update") || !params["update"].is_object()) {
            return out;
        }
        const json& update = params["update"];
        std::string kind = update.value("sessionUpdate", "");
        if (kind.empty()) {
            kind = update.value("kind", "");
        }

        if (kind == "agent_thought_chunk") {
            const std::string text = extract_text_content(update);
            if (!text.empty()) {
                out.emplace_back(core::ThoughtDelta{text, std::nullopt});
            }
            return out;
        }
        if (kind == "agent_message_chunk") {
            const std::string text = extract_text_content(update);
            if (!text.empty()) {
                out.emplace_back(core::TextDelta{text, std::nullopt});
            }
            return out;
        }
        if (kind == "session_info_update" || kind == "session_info") {
            std::string title;
            if (update.contains("title") && update["title"].is_string()) {
                title = update["title"].get<std::string>();
            } else if (update.contains("sessionTitle") &&
                       update["sessionTitle"].is_string()) {
                title = update["sessionTitle"].get<std::string>();
            } else if (params.contains("title") && params["title"].is_string()) {
                title = params["title"].get<std::string>();
            }
            out.emplace_back(core::SessionInfoUpdate{std::move(title)});
            return out;
        }
        if (kind == "tool_call") {
            const std::string id = update.value("toolCallId", "");
            auto& st = impl_->tools[id];
            if (update.contains("title") && update["title"].is_string()) {
                st.title = update["title"].get<std::string>();
            }
            if (update.contains("name") && update["name"].is_string()) {
                st.name = update["name"].get<std::string>();
            }
            if (update.contains("kind") && update["kind"].is_string()) {
                st.kind = update["kind"].get<std::string>();
            }
            const std::string tgt = extract_target_from_update(update);
            if (!tgt.empty()) {
                st.target = tgt;
            }
            if (update.contains("content") && update["content"].is_array()) {
                std::string text;
                std::vector<core::ToolDiff> diffs;
                extract_tool_content_and_diffs(update["content"], text, diffs);
                if (!text.empty()) {
                    st.output_text = std::move(text);
                    st.has_output = true;
                }
                if (!diffs.empty()) {
                    st.diffs = std::move(diffs);
                }
            }

            core::ToolStart ev;
            ev.tool_call_id = id;
            ev.title = st.title;
            ev.name = st.name;
            ev.kind = st.kind;
            ev.target = st.target;
            if (update.contains("rawInput") && !update["rawInput"].is_null()) {
                ev.raw_input = update["rawInput"].is_string()
                                   ? update["rawInput"].get<std::string>()
                                   : update["rawInput"].dump();
            }
            out.emplace_back(std::move(ev));

            const std::string status = update.value("status", "pending");
            if (status == "completed" || status == "failed" || status == "cancelled") {
                core::ToolDone done;
                done.tool_call_id = id;
                done.status = status;
                done.title = st.title;
                done.kind = st.kind;
                done.target = st.target;
                done.output_text = st.output_text;
                done.has_output = st.has_output;
                done.diffs = st.diffs;
                out.emplace_back(std::move(done));
                impl_->tools.erase(id);
            }
            return out;
        }
        if (kind == "tool_call_update") {
            const std::string id = update.value("toolCallId", "");
            auto& st = impl_->tools[id];
            if (update.contains("title") && update["title"].is_string()) {
                st.title = update["title"].get<std::string>();
            }
            if (update.contains("name") && update["name"].is_string()) {
                st.name = update["name"].get<std::string>();
            }
            if (update.contains("kind") && update["kind"].is_string()) {
                st.kind = update["kind"].get<std::string>();
            }
            const std::string tgt = extract_target_from_update(update);
            if (!tgt.empty()) {
                st.target = tgt;
            }

            std::string chunk_text;
            std::vector<core::ToolDiff> chunk_diffs;
            bool replaced_content = false;
            if (update.contains("content") && update["content"].is_array()) {
                extract_tool_content_and_diffs(update["content"], chunk_text, chunk_diffs);
                st.output_text = chunk_text;
                st.has_output = !chunk_text.empty();
                st.diffs = chunk_diffs;
                replaced_content = true;
            }
            if (update.contains("rawOutput") && !update["rawOutput"].is_null() && !st.has_output) {
                const std::string raw_txt = extract_raw_output_text(update["rawOutput"]);
                if (!raw_txt.empty()) {
                    st.output_text = raw_txt;
                    st.has_output = true;
                    chunk_text = raw_txt;
                }
            }

            const std::string status = update.value("status", "in_progress");
            if (status == "completed" || status == "failed" || status == "cancelled") {
                core::ToolDone done;
                done.tool_call_id = id;
                done.status = status;
                done.title = st.title;
                done.kind = st.kind;
                done.target = st.target;
                done.output_text = st.output_text;
                done.has_output = st.has_output;
                done.diffs = st.diffs;
                if (status == "failed" && !done.output_text.empty()) {
                    done.error_message = done.output_text;
                }
                out.emplace_back(std::move(done));
                impl_->tools.erase(id);
            } else {
                core::ToolUpdate tu;
                tu.tool_call_id = id;
                tu.status = status;
                tu.title = st.title;
                tu.kind = st.kind;
                tu.target = st.target;
                tu.output_text = chunk_text;
                tu.replace_output = replaced_content;
                tu.diffs = std::move(chunk_diffs);
                out.emplace_back(std::move(tu));
            }
            return out;
        }
        if (kind == "plan") {
            core::PlanUpdate pu;
            if (update.contains("entries") && update["entries"].is_array()) {
                for (const auto& entry : update["entries"]) {
                    if (!entry.is_object()) continue;
                    core::PlanEntry pe;
                    pe.content = entry.value("content", "");
                    pe.priority = entry.value("priority", "medium");
                    pe.status = entry.value("status", "pending");
                    pu.entries.push_back(std::move(pe));
                }
            }
            out.emplace_back(std::move(pu));
            return out;
        }
        if (kind == "usage_update") {
            core::UsageUpdate uu;
            if (update.contains("usage") && update["usage"].is_object()) {
                uu.usage = parse_usage_obj(update["usage"]);
            } else {
                uu.usage = parse_usage_obj(update);
            }
            out.emplace_back(std::move(uu));
            return out;
        }
        if (kind == "available_commands_update") {
            core::AvailableCommandsUpdate acu;
            const json* arr = nullptr;
            if (update.contains("availableCommands") && update["availableCommands"].is_array()) {
                arr = &update["availableCommands"];
            } else if (update.contains("commands") && update["commands"].is_array()) {
                arr = &update["commands"];
            }
            if (arr != nullptr) {
                for (const auto& cmd : *arr) {
                    if (!cmd.is_object()) continue;
                    core::ServerCommand sc;
                    sc.name = cmd.value("name", "");
                    sc.description = cmd.value("description", "");
                    if (!sc.name.empty()) {
                        acu.commands.push_back(std::move(sc));
                    }
                }
            }
            out.emplace_back(std::move(acu));
            return out;
        }
        // Unknown sessionUpdate types are safe no-ops.
        return out;
    }

    return out;
}

std::string AcpNormalizer::build_permission_reply_json(
    const core::RpcId& rpc_id,
    const std::optional<std::string>& selected_option_id) {
    json j = {
        {"jsonrpc", "2.0"},
        {"id", rpc_id_to_json(rpc_id)},
    };
    if (selected_option_id.has_value()) {
        j["result"] = {
            {"outcome", {
                {"outcome", "selected"},
                {"optionId", *selected_option_id},
            }},
        };
    } else {
        j["result"] = {
            {"outcome", {
                {"outcome", "cancelled"},
            }},
        };
    }
    return j.dump();
}

// ---------------------------------------------------------------------------
// AcpBackend
// ---------------------------------------------------------------------------

struct AcpBackend::Impl {
    enum class State : std::uint8_t {
        idle,
        initializing,
        listing_sessions,
        creating_session,
        ready,
        prompt_in_flight,
        auth_required,
        closed
    };

    explicit Impl(BackendOptions opts) : options(std::move(opts)) {}

    bool send_rpc_json(const json& j) {
        const std::string line = j.dump();
        if (options.event_tap != nullptr) {
            options.event_tap->record("out", line);
        }
        return proc.queue_write(line + "\n");
    }

    std::int64_t next_id() noexcept { return next_rpc_id++; }

    json session_params_base() const {
        json params = {
            {"cwd", options.cwd.empty() ? "/" : options.cwd},
            {"mcpServers", json::array()},
        };
        if (!options.add_dirs.empty()) {
            params["additionalDirectories"] = options.add_dirs;
        }
        return params;
    }

    void send_session_create_or_load(const std::optional<std::string>& load_id) {
        session_using_load = false;
        resume_fallback_tried = false;
        json params = session_params_base();
        if (load_id.has_value() && !load_id->empty()) {
            session_rpc_id = next_id();
            state = State::creating_session;
            session_using_load = true;
            params["sessionId"] = *load_id;
            send_rpc_json({
                {"jsonrpc", "2.0"},
                {"id", session_rpc_id},
                {"method", "session/load"},
                {"params", std::move(params)},
            });
        } else {
            session_rpc_id = next_id();
            state = State::creating_session;
            send_rpc_json({
                {"jsonrpc", "2.0"},
                {"id", session_rpc_id},
                {"method", "session/new"},
                {"params", std::move(params)},
            });
        }
    }

    void send_session_resume(std::string_view id) {
        session_rpc_id = next_id();
        state = State::creating_session;
        resume_fallback_tried = true;
        json params = session_params_base();
        params["sessionId"] = std::string(id);
        send_rpc_json({
            {"jsonrpc", "2.0"},
            {"id", session_rpc_id},
            {"method", "session/resume"},
            {"params", std::move(params)},
        });
    }

    void dispatch_frame(const FrameJson& frame, const EventEmitFn& emit) {
        if (options.event_tap != nullptr) {
            options.event_tap->record("in", frame.raw_line);
        }
        const json& msg = frame.value;

        // Global -32000 auth failure
        if (msg.contains("error") && msg["error"].is_object() &&
            msg["error"].value("code", 0) == -32000) {
            state = State::auth_required;
            emit(core::AuthRequired{
                "Authentication required. Run 'agy acp --login' or export GEMINI_API_KEY."});
            return;
        }

        const bool is_response = !msg.contains("method") &&
                                 (msg.contains("result") || msg.contains("error")) &&
                                 msg.contains("id") && msg["id"].is_number_integer();

        if (is_response && ui_list_rpc_id != 0 &&
            msg["id"].get<std::int64_t>() == ui_list_rpc_id) {
            ui_list_rpc_id = 0;
            core::SessionListUpdate update;
            if (msg.contains("result") && msg["result"].is_object()) {
                const auto& res = msg["result"];
                if (res.contains("sessions") && res["sessions"].is_array()) {
                    for (const auto& item : res["sessions"]) {
                        if (!item.is_object()) {
                            continue;
                        }
                        core::SessionSummary summary;
                        if (item.contains("sessionId") && item["sessionId"].is_string()) {
                            summary.session_id = item["sessionId"].get<std::string>();
                        } else if (item.contains("id") && item["id"].is_string()) {
                            summary.session_id = item["id"].get<std::string>();
                        }
                        summary.title = item.value("title", std::string{});
                        summary.cwd = item.value("cwd", std::string{});
                        summary.updated_at = item.value("updatedAt", std::string{});
                        if (summary.updated_at.empty()) {
                            summary.updated_at = item.value("updated_at", std::string{});
                        }
                        if (!summary.session_id.empty()) {
                            update.sessions.push_back(std::move(summary));
                        }
                    }
                }
            }
            emit(std::move(update));
            return;
        }

        if (is_response && logout_rpc_id != 0 &&
            msg["id"].get<std::int64_t>() == logout_rpc_id) {
            logout_rpc_id = 0;
            core::AuthLogoutResult result;
            if (msg.contains("error") && msg["error"].is_object()) {
                result.ok = false;
                result.message = msg["error"].value("message", "ACP logout failed");
            } else {
                result.ok = true;
                result.message = "Logged out of Antigravity.";
            }
            emit(std::move(result));
            return;
        }

        if (state == State::initializing && is_response &&
            msg["id"].get<std::int64_t>() == init_rpc_id) {
            if (msg.contains("error")) {
                const std::string errmsg = msg["error"].value("message", "ACP initialize failed");
                emit(core::SessionError{errmsg, msg["error"].value("code", 0)});
                proc.terminate(200, 100);
                exit_emitted = true;
                state = State::closed;
                emit(core::BackendExited{1, 0, false, errmsg});
                return;
            }
            const json res = msg.value("result", json::object());
            if (res.contains("agentCapabilities") && res["agentCapabilities"].is_object()) {
                const auto& caps = res["agentCapabilities"];
                can_load_session = caps.value("loadSession", caps.value("load_session", false));
            }
            embedded_context = result_supports_embedded_context(res);
            can_logout = result_advertises_logout(res);
            tier = extract_antigravity_tier(res);
            if (res.contains("agentInfo") && res["agentInfo"].is_object()) {
                agent_name = res["agentInfo"].value("name", "");
            }

            if (!options.resume_session_id.empty()) {
                send_session_create_or_load(options.resume_session_id);
            } else if (options.continue_latest && can_load_session) {
                list_rpc_id = next_id();
                state = State::listing_sessions;
                send_rpc_json({
                    {"jsonrpc", "2.0"},
                    {"id", list_rpc_id},
                    {"method", "session/list"},
                    {"params", {{"cwd", options.cwd.empty() ? "/" : options.cwd}}},
                });
            } else {
                send_session_create_or_load(std::nullopt);
            }
            return;
        }

        if (state == State::listing_sessions && is_response &&
            msg["id"].get<std::int64_t>() == list_rpc_id) {
            std::optional<std::string> newest;
            if (msg.contains("result") && msg["result"].is_object()) {
                const auto& res = msg["result"];
                if (res.contains("sessions") && res["sessions"].is_array() && !res["sessions"].empty()) {
                    const auto& first = res["sessions"][0];
                    if (first.is_object() && first.contains("sessionId") && first["sessionId"].is_string()) {
                        newest = first["sessionId"].get<std::string>();
                    }
                }
            }
            send_session_create_or_load(newest);
            return;
        }

        if (state == State::creating_session && is_response &&
            msg["id"].get<std::int64_t>() == session_rpc_id) {
            if (msg.contains("error")) {
                const int code = msg["error"].value("code", 0);
                if (session_using_load && !resume_fallback_tried && code == -32601 &&
                    !options.resume_session_id.empty()) {
                    send_session_resume(options.resume_session_id);
                    return;
                }
                const std::string errmsg = msg["error"].value("message", "ACP session creation failed");
                emit(core::SessionError{errmsg, code});
                proc.terminate(200, 100);
                exit_emitted = true;
                state = State::closed;
                emit(core::BackendExited{1, 0, false, errmsg});
                return;
            }
            const json res = msg.value("result", json::object());
            session_id = res.value("sessionId", "");
            if (session_id.empty() && !options.resume_session_id.empty()) {
                session_id = options.resume_session_id;
            }

            core::SessionInit init_ev;
            init_ev.session_id = session_id;
            init_ev.agent_name = agent_name;
            init_ev.can_load_session = can_load_session;
            init_ev.can_logout = can_logout;
            init_ev.embedded_context = embedded_context;
            init_ev.tier = tier;
            init_ev.model = options.model;
            init_ev.mode = options.mode;

            if (res.contains("modes") && res["modes"].is_object()) {
                const auto& modes = res["modes"];
                if (init_ev.mode.empty()) {
                    init_ev.mode = modes.value("currentModeId", "");
                }
                if (modes.contains("availableModes") && modes["availableModes"].is_array()) {
                    for (const auto& m : modes["availableModes"]) {
                        if (m.is_object() && m.contains("id") && m["id"].is_string()) {
                            init_ev.available_modes.push_back(m["id"].get<std::string>());
                        }
                    }
                }
            }
            if (res.contains("configOptions") && res["configOptions"].is_array()) {
                const AcpConfigIds ids = discover_acp_config_ids(res.dump());
                model_config_id = ids.model;
                mode_config_id = ids.mode;
                effort_config_id = ids.effort;
                for (const auto& co : res["configOptions"]) {
                    if (!co.is_object()) continue;
                    const std::string cat = co.value("category", "");
                    const std::string cid = co.value("id", "");
                    if (cat == "model" || cid == "model") {
                        if (init_ev.model.empty()) {
                            init_ev.model = co.value("currentValue", "");
                        }
                        if (co.contains("options") && co["options"].is_array()) {
                            for (const auto& opt : co["options"]) {
                                if (opt.is_object() && opt.contains("value") && opt["value"].is_string()) {
                                    init_ev.available_models.push_back(opt["value"].get<std::string>());
                                }
                            }
                        }
                    }
                }
            }

            // ACP session/new responses may advertise the model catalogue either
            // at the top level (`availableModels`) or under `models`. Accept both
            // string slugs and object entries, preserving wire order.
            if (res.contains("availableModels")) {
                collect_model_catalogue(
                    res["availableModels"], init_ev.available_models, init_ev.model);
            }
            if (res.contains("models")) {
                collect_model_catalogue(
                    res["models"], init_ev.available_models, init_ev.model);
            }

            active_model = init_ev.model;
            normalizer.set_active_model(active_model);
            state = State::ready;

            if (!options.model.empty()) {
                apply_model(options.model);
            }
            if (!options.mode.empty()) {
                apply_mode(options.mode);
            }
            if (!options.effort.empty()) {
                apply_effort(options.effort);
            }

            emit(std::move(init_ev));

            if (!queued_prompts.empty()) {
                QueuedPrompt next_p = std::move(queued_prompts.front());
                queued_prompts.pop_front();
                dispatch_prompt(next_p.text, next_p.resources);
            }
            return;
        }

        // Ignore responses to set_model / set_mode / set_config_option (never match requests!)
        if (is_response) {
            const std::int64_t id = msg["id"].get<std::int64_t>();
            if (ignored_rpc_ids.erase(id) > 0) {
                return;
            }
        }

        // Unknown Agent->Client RPC request (except session/request_permission)
        if (msg.contains("method") && msg.contains("id") &&
            msg.value("method", "") != "session/request_permission") {
            send_rpc_json({
                {"jsonrpc", "2.0"},
                {"id", msg["id"]},
                {"error", {{"code", -32601}, {"message", "Method not implemented by agy-lite"}}},
            });
            return;
        }

        std::int64_t elapsed_ms = 0;
        if (state == State::prompt_in_flight) {
            elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - prompt_start)
                             .count();
        }
        auto events = normalizer.normalize_line(frame.raw_line, elapsed_ms);
        for (auto& ev : events) {
            if (std::holds_alternative<core::TurnComplete>(ev)) {
                auto& tc = std::get<core::TurnComplete>(ev);
                if (in_flight_prompts > 0) {
                    --in_flight_prompts;
                }
                tc.final = in_flight_prompts == 0;
                if (tc.final) {
                    state = State::ready;
                    if (!queued_prompts.empty() && tc.stop_reason != "cancelled") {
                        QueuedPrompt next_p = std::move(queued_prompts.front());
                        queued_prompts.pop_front();
                        dispatch_prompt(next_p.text, next_p.resources);
                    }
                } else {
                    state = State::prompt_in_flight;
                }
            }
            emit(std::move(ev));
        }
    }

    bool dispatch_prompt(
        std::string_view text,
        const std::vector<core::PromptResource>& resources = {}) {
        const std::int64_t pid = next_id();
        prompt_start = std::chrono::steady_clock::now();
        normalizer.set_active_prompt_id(pid);
        state = State::prompt_in_flight;
        ++in_flight_prompts;

        json prompt = json::array();
        if (!text.empty()) {
            prompt.push_back({{"type", "text"}, {"text", std::string(text)}});
        }
        for (const auto& resource : resources) {
            if (embedded_context) {
                prompt.push_back({
                    {"type", "resource"},
                    {"resource", {
                        {"uri", resource.uri},
                        {"mimeType", resource.mime_type},
                        {"text", resource.text},
                    }},
                });
            } else {
                std::string contextual = "\n\n[@" + resource.uri + "]\n";
                contextual.append(resource.text);
                prompt.push_back({{"type", "text"}, {"text", std::move(contextual)}});
            }
        }
        if (prompt.empty()) {
            prompt.push_back({{"type", "text"}, {"text", std::string(text)}});
        }

        return send_rpc_json({
            {"jsonrpc", "2.0"},
            {"id", pid},
            {"method", "session/prompt"},
            {"params", {
                {"sessionId", session_id},
                {"prompt", std::move(prompt)},
            }},
        });
    }

    bool apply_model(std::string_view model_id) {
        active_model = std::string(model_id);
        normalizer.set_active_model(active_model);
        const std::int64_t id = next_id();
        ignored_rpc_ids[id] = true;
        if (!model_config_id.empty()) {
            return send_rpc_json({
                {"jsonrpc", "2.0"},
                {"id", id},
                {"method", "session/set_config_option"},
                {"params", {
                    {"sessionId", session_id},
                    {"configId", model_config_id},
                    {"value", std::string(model_id)},
                }},
            });
        }
        return send_rpc_json({
            {"jsonrpc", "2.0"},
            {"id", id},
            {"method", "session/set_model"},
            {"params", {
                {"sessionId", session_id},
                {"modelId", std::string(model_id)},
            }},
        });
    }

    bool apply_mode(std::string_view mode_id) {
        const std::int64_t id = next_id();
        ignored_rpc_ids[id] = true;
        if (!mode_config_id.empty()) {
            return send_rpc_json({
                {"jsonrpc", "2.0"},
                {"id", id},
                {"method", "session/set_config_option"},
                {"params", {
                    {"sessionId", session_id},
                    {"configId", mode_config_id},
                    {"value", std::string(mode_id)},
                }},
            });
        }
        return send_rpc_json({
            {"jsonrpc", "2.0"},
            {"id", id},
            {"method", "session/set_mode"},
            {"params", {
                {"sessionId", session_id},
                {"modeId", std::string(mode_id)},
            }},
        });
    }

    bool apply_effort(std::string_view effort) {
        const std::int64_t id = next_id();
        ignored_rpc_ids[id] = true;
        const std::string cfg_id = effort_config_id.empty() ? "thought_level" : effort_config_id;
        return send_rpc_json({
            {"jsonrpc", "2.0"},
            {"id", id},
            {"method", "session/set_config_option"},
            {"params", {
                {"sessionId", session_id},
                {"configId", cfg_id},
                {"value", std::string(effort)},
            }},
        });
    }

    bool request_session_list() {
        if (state != State::ready && state != State::prompt_in_flight) {
            return false;
        }
        if (ui_list_rpc_id != 0) {
            return true;
        }
        const std::int64_t id = next_id();
        ui_list_rpc_id = id;
        if (!send_rpc_json({
                {"jsonrpc", "2.0"},
                {"id", id},
                {"method", "session/list"},
                {"params", {{"cwd", options.cwd.empty() ? "/" : options.cwd}}},
            })) {
            ui_list_rpc_id = 0;
            return false;
        }
        return true;
    }

    bool request_auth_logout() {
        if (state == State::idle || state == State::closed) {
            return false;
        }
        if (logout_rpc_id != 0) {
            return true;
        }
        const std::int64_t id = next_id();
        logout_rpc_id = id;
        json params = json::object();
        if (!session_id.empty()) {
            params["sessionId"] = session_id;
        }
        if (!send_rpc_json({
                {"jsonrpc", "2.0"},
                {"id", id},
                {"method", "auth/logout"},
                {"params", std::move(params)},
            })) {
            logout_rpc_id = 0;
            return false;
        }
        return true;
    }

    bool add_directory(std::string_view path) {
        const std::string directory(path);
        if (directory.empty()) {
            return false;
        }
        if (std::find(options.add_dirs.begin(), options.add_dirs.end(), directory) ==
            options.add_dirs.end()) {
            options.add_dirs.push_back(directory);
        }
        if (state != State::ready && state != State::prompt_in_flight) {
            return true;
        }
        const std::int64_t id = next_id();
        ignored_rpc_ids[id] = true;
        return send_rpc_json({
            {"jsonrpc", "2.0"},
            {"id", id},
            {"method", "session/set_config_option"},
            {"params", {
                {"sessionId", session_id},
                {"configId", "additional_directories"},
                {"value", options.add_dirs},
            }},
        });
    }

    BackendOptions options;
    ProcessPipe proc;
    JsonRpcFramer framer;
    AcpNormalizer normalizer;

    State state{State::idle};
    std::int64_t next_rpc_id{1};
    std::int64_t init_rpc_id{0};
    std::int64_t list_rpc_id{0};
    std::int64_t ui_list_rpc_id{0};
    std::int64_t session_rpc_id{0};
    std::int64_t logout_rpc_id{0};
    std::unordered_map<std::int64_t, bool> ignored_rpc_ids;

    std::string session_id;
    std::string agent_name;
    std::string active_model;
    std::string model_config_id;
    std::string mode_config_id;
    std::string effort_config_id;
    std::string tier;
    bool can_load_session{false};
    bool can_logout{false};
    bool embedded_context{false};
    bool session_using_load{false};
    bool resume_fallback_tried{false};
    bool exit_emitted{false};
    int in_flight_prompts{0};
    std::string stderr_partial;

    struct QueuedPrompt {
        std::string text;
        std::vector<core::PromptResource> resources;
    };
    std::deque<QueuedPrompt> queued_prompts;
    std::chrono::steady_clock::time_point prompt_start;
};

AcpBackend::AcpBackend(BackendOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

AcpBackend::~AcpBackend() {
    stop();
}

bool AcpBackend::start(std::string& error_out) {
    SpawnOptions spawn;
    spawn.executable = impl_->options.agy_bin;
    spawn.cwd = impl_->options.cwd;
    spawn.args.emplace_back("acp");
    for (const auto& dir : impl_->options.add_dirs) {
        spawn.args.emplace_back("--add-dir");
        spawn.args.push_back(dir);
    }
    if (!impl_->options.agent.empty()) {
        spawn.args.emplace_back("--agent");
        spawn.args.push_back(impl_->options.agent);
    }
    if (impl_->options.sandbox) {
        spawn.args.emplace_back("--sandbox");
    }
    if (impl_->options.dangerously_skip_permissions) {
        spawn.args.emplace_back("--dangerously-skip-permissions");
    }
    if (impl_->options.disable_telemetry) {
        spawn.args.emplace_back("--disable-telemetry");
    }
    if (impl_->options.process_per_session) {
        spawn.args.emplace_back("--process-per-session");
    }
    if (!impl_->options.log_file.empty()) {
        spawn.args.emplace_back("--log-file");
        spawn.args.push_back(impl_->options.log_file);
    }
    for (const auto& flag : impl_->options.extra_flags) {
        spawn.args.push_back(flag);
    }

    if (!impl_->proc.spawn(spawn, error_out)) {
        return false;
    }

    impl_->state = Impl::State::initializing;
    impl_->init_rpc_id = impl_->next_id();
    const bool ok = impl_->send_rpc_json({
        {"jsonrpc", "2.0"},
        {"id", impl_->init_rpc_id},
        {"method", "initialize"},
        {"params", {
            {"protocolVersion", 1},
            {"clientInfo", {{"name", "agy-lite"}, {"version", "0.1.0"}}},
            {"clientCapabilities", {
                {"fs", {{"readTextFile", false}, {"writeTextFile", false}}},
                {"terminal", false},
            }},
        }},
    });
    if (!ok) {
        error_out = "Failed to send ACP initialize frame";
        stop();
        return false;
    }
    return true;
}

void AcpBackend::stop() {
    if (impl_ && impl_->state != Impl::State::closed) {
        impl_->proc.terminate(1000, 500);
        impl_->state = Impl::State::closed;
    }
}

bool AcpBackend::send_prompt(std::string_view text) {
    return send_prompt_with_resources(text, {});
}

bool AcpBackend::send_prompt_with_resources(
    std::string_view text,
    const std::vector<core::PromptResource>& resources) {
    if (impl_->state == Impl::State::closed || impl_->state == Impl::State::auth_required) {
        return false;
    }
    if (impl_->state == Impl::State::ready ||
        impl_->state == Impl::State::prompt_in_flight) {
        return impl_->dispatch_prompt(text, resources);
    }
    impl_->queued_prompts.push_back(Impl::QueuedPrompt{std::string(text), resources});
    return true;
}

bool AcpBackend::request_auth_logout() { return impl_->request_auth_logout(); }

bool AcpBackend::add_directory(std::string_view path) {
    return impl_->add_directory(path);
}

bool AcpBackend::cancel_turn() {
    impl_->queued_prompts.clear();
    impl_->in_flight_prompts = 0;
    if (impl_->session_id.empty()) {
        return false;
    }
    return impl_->send_rpc_json({
        {"jsonrpc", "2.0"},
        {"method", "session/cancel"},
        {"params", {{"sessionId", impl_->session_id}}},
    });
}

bool AcpBackend::send_permission_reply(
    const core::RpcId& rpc_id,
    const std::optional<std::string>& selected_option_id) {
    const std::string line = AcpNormalizer::build_permission_reply_json(rpc_id, selected_option_id);
    if (impl_->options.event_tap != nullptr) {
        impl_->options.event_tap->record("out", line);
    }
    return impl_->proc.queue_write(line + "\n");
}

bool AcpBackend::set_model(std::string_view model_id) {
    if (impl_->state != Impl::State::ready && impl_->state != Impl::State::prompt_in_flight) {
        impl_->options.model = std::string(model_id);
        return true;
    }
    return impl_->apply_model(model_id);
}

bool AcpBackend::set_mode(std::string_view mode_id) {
    if (impl_->state != Impl::State::ready && impl_->state != Impl::State::prompt_in_flight) {
        impl_->options.mode = std::string(mode_id);
        return true;
    }
    return impl_->apply_mode(mode_id);
}

bool AcpBackend::set_effort(std::string_view effort) {
    if (impl_->state != Impl::State::ready && impl_->state != Impl::State::prompt_in_flight) {
        impl_->options.effort = std::string(effort);
        return true;
    }
    return impl_->apply_effort(effort);
}

bool AcpBackend::request_session_list() { return impl_->request_session_list(); }

std::vector<int> AcpBackend::poll_read_fds() const {
    std::vector<int> fds;
    if (impl_->proc.stdout_fd() >= 0) {
        fds.push_back(impl_->proc.stdout_fd());
    }
    if (impl_->proc.stderr_fd() >= 0) {
        fds.push_back(impl_->proc.stderr_fd());
    }
    return fds;
}

int AcpBackend::poll_write_fd() const {
    if (impl_->proc.has_pending_writes()) {
        return impl_->proc.stdin_fd();
    }
    return -1;
}

void AcpBackend::on_fd_ready(
    int fd,
    short revents,
    const EventEmitFn& emit,
    const StderrLineFn& on_stderr) {
    const auto ev_mask = static_cast<unsigned short>(revents);
    constexpr auto kReadMask = static_cast<unsigned short>(POLLIN | POLLHUP | POLLERR);
    constexpr auto kWriteErrMask = static_cast<unsigned short>(POLLERR | POLLHUP | POLLNVAL);
    if (fd == impl_->proc.stdin_fd()) {
        if ((ev_mask & kWriteErrMask) != 0) {
            impl_->proc.close_stdin();
        } else if ((ev_mask & static_cast<unsigned short>(POLLOUT)) != 0) {
            impl_->proc.flush_writes();
        }
    }

    std::array<char, 8192> buf{};
    if (fd == impl_->proc.stdout_fd() && (ev_mask & kReadMask) != 0) {
        bool eof = false;
        while (true) {
            const ssize_t n = impl_->proc.read_stdout(buf.data(), buf.size(), eof);
            if (n > 0) {
                auto frames = impl_->framer.feed(
                    std::string_view(buf.data(), static_cast<std::size_t>(n)));
                for (const auto& f : frames) {
                    if (std::holds_alternative<FrameWarning>(f)) {
                        emit(core::ProtocolWarning{std::get<FrameWarning>(f).message});
                    } else {
                        impl_->dispatch_frame(std::get<FrameJson>(f), emit);
                    }
                }
            } else {
                break;
            }
        }
        if (eof) {
            auto tail = impl_->framer.finish();
            for (const auto& f : tail) {
                if (std::holds_alternative<FrameWarning>(f)) {
                    emit(core::ProtocolWarning{std::get<FrameWarning>(f).message});
                } else {
                    impl_->dispatch_frame(std::get<FrameJson>(f), emit);
                }
            }
            impl_->proc.close_stdout();
        }
    }

    if (fd == impl_->proc.stderr_fd() && (ev_mask & kReadMask) != 0) {
        bool eof = false;
        while (true) {
            const ssize_t n = impl_->proc.read_stderr(buf.data(), buf.size(), eof);
            if (n > 0) {
                impl_->stderr_partial.append(buf.data(), static_cast<std::size_t>(n));
                std::size_t pos = 0;
                while (true) {
                    const std::size_t nl = impl_->stderr_partial.find('\n', pos);
                    if (nl == std::string::npos) {
                        impl_->stderr_partial.erase(0, pos);
                        break;
                    }
                    if (on_stderr) {
                        on_stderr(std::string_view(impl_->stderr_partial).substr(pos, nl - pos));
                    }
                    pos = nl + 1;
                }
            } else {
                break;
            }
        }
        if (eof) {
            if (!impl_->stderr_partial.empty()) {
                if (on_stderr) {
                    on_stderr(impl_->stderr_partial);
                }
                impl_->stderr_partial.clear();
            }
            impl_->proc.close_stderr();
        }
    }

    if (impl_->proc.stdout_fd() < 0 && impl_->proc.stderr_fd() < 0 && !impl_->exit_emitted) {
        const ExitStatus st = impl_->proc.terminate(200, 100);
        impl_->exit_emitted = true;
        impl_->state = Impl::State::closed;
        emit(core::BackendExited{
            st.exit_code,
            st.signal_num,
            st.exit_code == 0 && st.signal_num == 0,
            st.signal_num != 0 ? "Child terminated by signal" : "Child exited",
        });
    }
}

void AcpBackend::tick(const EventEmitFn& emit) {
    if (!impl_->exit_emitted && impl_->state != Impl::State::closed && !impl_->proc.is_running() &&
        impl_->proc.stdout_fd() < 0 && impl_->proc.stderr_fd() < 0) {
        const ExitStatus st = impl_->proc.last_exit_status();
        impl_->exit_emitted = true;
        impl_->state = Impl::State::closed;
        emit(core::BackendExited{
            st.exit_code,
            st.signal_num,
            st.exit_code == 0 && st.signal_num == 0,
            "Child exited",
        });
    }
}

bool AcpBackend::is_alive() const {
    return impl_->state != Impl::State::closed && impl_->proc.is_running();
}

std::optional<int> AcpBackend::child_pid() const {
    return impl_->proc.pid();
}

}  // namespace agy::transport
