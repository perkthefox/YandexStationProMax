#include "assistant/chatgpt_oauth.hpp"

#include "assistant/proxy_selector.hpp"
#include "assistant/smart_dns.hpp"
#include "net/http_client.hpp"
#include "system/station_helpers.hpp"
#include "utils/logger.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>

namespace openstation {
namespace chatgpt_oauth {
namespace {

int64_t epoch_now() {
    return static_cast<int64_t>(std::time(nullptr));
}

int64_t steady_now_s() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string trim_copy(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

bool is_loopback_or_private_ip(const std::string& ip) {
    if (ip.empty() || ip == "0.0.0.0" || ip == "::" || ip == "::1" ||
        ip.rfind("127.", 0) == 0 || ip.rfind("10.", 0) == 0 ||
        ip.rfind("192.168.", 0) == 0 || ip.rfind("169.254.", 0) == 0) {
        return true;
    }
    if (ip.rfind("172.", 0) == 0) {
        int b = std::atoi(ip.c_str() + 4);
        if (b >= 16 && b <= 31) return true;
    }
    if (ip.rfind("100.", 0) == 0) {
        int b = std::atoi(ip.c_str() + 4);
        if (b >= 64 && b <= 127) return true;
    }
    if (ip.size() >= 2 && (ip[0] == 'f' || ip[0] == 'F')) {
        const char c1 = static_cast<char>(std::tolower(static_cast<unsigned char>(ip[1])));
        if (c1 == 'c' || c1 == 'd') return true;
        if (c1 == 'e' && ip.size() >= 3) {
            const char c2 = static_cast<char>(std::tolower(static_cast<unsigned char>(ip[2])));
            if (c2 == '8' || c2 == '9' || c2 == 'a' || c2 == 'b') return true;
        }
    }
    return false;
}

std::string read_small_file(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rbe");
    if (!f) return {};
    std::string out;
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
        if (out.size() >= 128 * 1024) break;
    }
    std::fclose(f);
    return out;
}

std::string query_pereval_doh_ipv4(const std::string& domain, const std::atomic<bool>* abort_req) {
    const std::vector<unsigned char> q = build_dns_a_question(domain);
    if (q.empty()) return {};
    const std::vector<unsigned char> pkt = build_dns_query_packet(0, q);
    HttpClientRequest req;
    req.method = "POST";
    req.url = "https://free.pereval.top/dns-query";
    req.headers["Content-Type"] = "application/dns-message";
    req.headers["Accept"] = "application/dns-message";
    req.body.assign(reinterpret_cast<const char*>(pkt.data()), pkt.size());
    req.timeout_ms = 3000;
    req.max_redirects = 0;
    req.max_body_bytes = 4096;
    req.abort_req = abort_req;
    const HttpClientResponse resp = http_perform(req);
    if (!resp.ok || resp.status_code != 200 || resp.body.empty()) return {};
    const auto ips = parse_smart_dns_reply(
        reinterpret_cast<const unsigned char*>(resp.body.data()), resp.body.size(), 0, q);
    for (const auto& ip : ips) {
        if (!is_loopback_or_private_ip(ip)) return ip;
    }
    return {};
}

} // namespace

bool is_retired_codex_model(const std::string& model) {
    return model == "gpt-5.4-mini" || model == "gpt-5.4" || model == "gpt-5.3-codex" ||
           model == "gpt-5.2" || model == "gpt-5.1-codex-mini" || model == "gpt-5" ||
           model == "gpt-5-mini" || model == "codex-mini-latest";
}

bool model_allowed(const std::string& model) {
    if (model.size() < 3 || model.size() > 64 || is_retired_codex_model(model)) return false;
    if (model == "gpt-6.2-sol" || model == "gpt-6.3-astra" || model == "gpt-6-luna" ||
        model == "gpt-6.2-astra" || model == "gpt-6.1-terra" || model == "gpt-6.1-sol" ||
        model == "gpt-6-astra" || model == "gpt-6-sol" || model == "gpt-5.6-luna" ||
        model == "gpt-5.6-sol" || model == "gpt-5.6-terra" || model == "gpt-reserve") {
        return true;
    }
    // Accept newer future gpt-* / codex-* slugs from the live catalog without requiring an OTA first.
    if (model.rfind("gpt-6", 0) != 0 && model.rfind("gpt-7", 0) != 0 && model.rfind("codex-", 0) != 0) {
        return false;
    }
    for (unsigned char uc : model) {
        const bool ok = (uc >= 'a' && uc <= 'z') || (uc >= '0' && uc <= '9') ||
                        uc == '-' || uc == '.' || uc == '_';
        if (!ok) return false;
    }
    return true;
}

std::string canonical_model(const std::string& model) {
    const std::string m = trim_copy(model);
    if (m == "gpt-5.4" || m == "gpt-5.2") return "gpt-6.3-astra";
    if (is_retired_codex_model(m)) return kDefaultModel;
    if (model_allowed(m)) return m;
    return kDefaultModel;
}

std::vector<std::string> parse_codex_models_catalog(const std::string& body) {
    std::vector<std::string> visible_fast;
    std::vector<std::string> visible_other;
    std::vector<std::string> hidden;
    json::Value root;
    if (!json::Parser::parse(body, root)) return {};
    const json::Value* arr = nullptr;
    if (root.is_obj()) {
        arr = root.get("models");
        if (!arr) arr = root.get("data");
    } else if (root.is_arr()) {
        arr = &root;
    }
    if (!arr || !arr->is_arr()) return {};
    std::unordered_set<std::string> seen;
    for (const auto& item : arr->arr_val) {
        if (!item.is_obj()) continue;
        std::string slug;
        if (const auto* s = item.get("slug"); s && s->is_str()) slug = trim_copy(s->as_str());
        else if (const auto* id = item.get("id"); id && id->is_str()) slug = trim_copy(id->as_str());
        if (slug.empty() || is_retired_codex_model(slug) || slug == "codex-auto-review") continue;
        bool safe = slug.size() >= 3 && slug.size() <= 64;
        for (unsigned char uc : slug) {
            if (!((uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') ||
                  (uc >= '0' && uc <= '9') || uc == '-' || uc == '.' || uc == '_')) {
                safe = false;
                break;
            }
        }
        if (!safe || !seen.insert(slug).second) continue;
        const std::string vis = item.get("visibility") && item.get("visibility")->is_str()
            ? item.get("visibility")->as_str() : "list";
        if (vis == "hide") {
            hidden.push_back(std::move(slug));
        } else if (slug.find("-sol") != std::string::npos || slug.find("-luna") != std::string::npos) {
            visible_fast.push_back(std::move(slug));
        } else {
            visible_other.push_back(std::move(slug));
        }
    }
    std::vector<std::string> out;
    out.reserve(visible_fast.size() + visible_other.size() + hidden.size());
    for (auto& s : visible_fast) out.push_back(std::move(s));
    for (auto& s : visible_other) out.push_back(std::move(s));
    for (auto& s : hidden) out.push_back(std::move(s));
    return out;
}

std::string extract_codex_http_error(const std::string& body) {
    const std::string trimmed = trim_copy(body);
    if (trimmed.empty()) return {};
    json::Value v;
    if (json::Parser::parse(trimmed, v) && v.is_obj()) {
        if (const auto* err = v.get("error")) {
            if (err->is_obj()) {
                if (const auto* m = err->get("message"); m && m->is_str() && !trim_copy(m->as_str()).empty()) {
                    return trim_copy(m->as_str());
                }
            } else if (err->is_str() && !trim_copy(err->as_str()).empty()) {
                return trim_copy(err->as_str());
            }
        }
        if (const auto* d = v.get("detail")) {
            if (d->is_str() && !trim_copy(d->as_str()).empty()) return trim_copy(d->as_str());
            if (d->is_obj()) {
                if (const auto* m = d->get("message"); m && m->is_str() && !trim_copy(m->as_str()).empty()) {
                    return trim_copy(m->as_str());
                }
            }
        }
        if (const auto* m = v.get("message"); m && m->is_str() && !trim_copy(m->as_str()).empty()) {
            return trim_copy(m->as_str());
        }
    }
    return {};
}

bool realtime_model_allowed(const std::string& model) {
    return model == "gpt-realtime-1.5" || model == "gpt-live-1.1-codex" ||
           model == "gpt-realtime-2.1-mini" || model == "gpt-realtime-2.1" ||
           model == "gpt-realtime-mini" || model == "gpt-realtime";
}

bool realtime_probe_model_allowed(const std::string& model) {
    return realtime_model_allowed(model) || model == "gpt-live-1.1" || model == "gpt-live-1.2";
}

std::string canonical_realtime_model(const std::string& model) {
    const std::string m = trim_copy(model);
    if (realtime_model_allowed(m)) return m;
    return kDefaultRealtimeModel;
}

std::vector<std::string> realtime_model_attempts(const std::string& requested, bool strict) {
    if (strict) {
        if (!realtime_probe_model_allowed(requested)) return {};
        return {requested};
    }
    std::vector<std::string> attempts{canonical_realtime_model(requested)};
    if (attempts.front() != kDefaultRealtimeModel) attempts.emplace_back(kDefaultRealtimeModel);
    attempts.emplace_back(); // Let the server choose its default with {}.
    return attempts;
}

bool resolve_realtime_mint_model(const std::string& attempted, const std::string& server_model,
                                 bool strict, std::string& effective) {
    effective.clear();
    if (strict && (!realtime_probe_model_allowed(attempted) ||
                   (!server_model.empty() && server_model != attempted))) return false;
    effective = server_model;
    // Unknown model on a strict probe needs WebSocket confirmation. In normal
    // operation choose an explicit WS target; {} did not request the first model.
    if (!strict && effective.empty()) effective = attempted.empty() ? kDefaultRealtimeModel : attempted;
    return true;
}

std::string canonical_realtime_voice(const std::string& voice) {
    const std::string v = trim_copy(voice);
    if (v == "alloy" || v == "ash" || v == "ballad" || v == "coral" || v == "echo" ||
        v == "sage" || v == "shimmer" || v == "verse" || v == "marin" || v == "cedar") {
        return v;
    }
    return kDefaultRealtimeVoice;
}

std::string sanitize_proxy(const std::string& raw) {
    std::string clean;
    clean.reserve(raw.size());
    for (unsigned char uc : raw) {
        if (uc <= 0x20 || uc >= 0x7F) continue;
        clean.push_back(static_cast<char>(uc));
        if (clean.size() >= 128) break;
    }
    if (clean.empty()) return kDefaultProxy;
    return clean;
}

bool base64url_decode(std::string_view in, std::string& out) {
    out.clear();
    static constexpr int8_t kDec[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,62,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,63,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    };
    uint32_t val = 0;
    int valb = -8;
    out.reserve((in.size() * 3) / 4);
    for (unsigned char c : in) {
        if (c == '=') break;
        int8_t d = kDec[c];
        if (d < 0) return false;
        val = (val << 6) | static_cast<uint32_t>(d);
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return true;
}

bool parse_jwt_claims(const std::string& jwt, JwtClaims& out) {
    out = JwtClaims{};
    const size_t d1 = jwt.find('.');
    if (d1 == std::string::npos) return false;
    const size_t d2 = jwt.find('.', d1 + 1);
    if (d2 == std::string::npos || d2 <= d1 + 1) return false;

    std::string payload;
    if (!base64url_decode(std::string_view(jwt).substr(d1 + 1, d2 - d1 - 1), payload)) return false;

    json::Value v;
    if (!json::Parser::parse(payload, v) || !v.is_obj()) return false;

    if (const auto* exp = v.get("exp"); exp && exp->is_num()) {
        out.exp = exp->as_i64(0);
    }
    if (const auto* em = v.get("email"); em && em->is_str()) {
        out.email = em->as_str();
    }
    if (const auto* prof = v.get("https://api.openai.com/profile"); prof && prof->is_obj()) {
        if (out.email.empty()) {
            if (const auto* em = prof->get("email"); em && em->is_str()) out.email = em->as_str();
        }
    }
    if (const auto* auth = v.get("https://api.openai.com/auth"); auth && auth->is_obj()) {
        if (const auto* acc = auth->get("chatgpt_account_id"); acc && acc->is_str()) {
            out.account_id = acc->as_str();
        }
        if (const auto* plan = auth->get("chatgpt_plan_type"); plan && plan->is_str()) {
            out.plan_type = plan->as_str();
        }
    }
    return true;
}

bool parse_codex_sse(const std::string& sse_body, CodexTurnResult& out) {
    out = CodexTurnResult{};
    std::unordered_set<std::string> seen_calls;
    std::unordered_set<std::string> seen_messages;
    std::string fallback_msg_text;

    auto extract_item = [&](const json::Value& item) {
        if (!item.is_obj()) return;
        const std::string itype = item.get("type") ? item.get("type")->as_str() : "";
        if (itype == "function_call") {
            const std::string cid = item.get("call_id") ? item.get("call_id")->as_str()
                                  : (item.get("id") ? item.get("id")->as_str() : "");
            const std::string name = item.get("name") ? item.get("name")->as_str() : "";
            const std::string args = item.get("arguments") ? item.get("arguments")->as_str() : "{}";
            const std::string dedup_key = cid.empty() ? ("anon:" + name + ":" + args) : cid;
            if (!name.empty() && seen_calls.insert(dedup_key).second) {
                out.tool_calls.push_back({cid.empty() ? ("call_" + std::to_string(out.tool_calls.size())) : cid,
                                          name, args});
            }
        } else if (itype == "message") {
            const std::string mid = item.get("id") ? item.get("id")->as_str() : "";
            if (!mid.empty() && !seen_messages.insert(mid).second) return;
            if (const auto* content = item.get("content"); content && content->is_arr()) {
                for (const auto& part : content->arr_val) {
                    if (!part.is_obj()) continue;
                    const std::string pt = part.get("type") ? part.get("type")->as_str() : "";
                    if (pt == "output_text" || pt == "text") {
                        if (const auto* t = part.get("text"); t && t->is_str() && !t->as_str().empty()) {
                            if (!fallback_msg_text.empty()) fallback_msg_text += "\n";
                            fallback_msg_text += t->as_str();
                        }
                    }
                }
            }
        }
    };

    auto handle_json = [&](const std::string& raw) {
        json::Value ev;
        if (!json::Parser::parse(raw, ev) || !ev.is_obj()) return;
        const std::string type = ev.get("type") ? ev.get("type")->as_str() : "";
        if (type == "response.output_text.delta") {
            if (const auto* d = ev.get("delta"); d && d->is_str()) {
                out.text += d->as_str();
            }
        } else if (type == "response.output_text.done") {
            if (out.text.empty()) {
                if (const auto* t = ev.get("text"); t && t->is_str()) out.text = t->as_str();
            }
        } else if (type == "response.output_item.done") {
            if (const auto* item = ev.get("item")) extract_item(*item);
        } else if (type == "response.completed" || type == "response.done") {
            out.completed = true;
            if (const auto* resp = ev.get("response"); resp && resp->is_obj()) {
                if (const auto* output = resp->get("output"); output && output->is_arr()) {
                    // Authoritative final output supersedes earlier fallback message snapshots when no IDs exist.
                    fallback_msg_text.clear();
                    seen_messages.clear();
                    for (const auto& item : output->arr_val) extract_item(item);
                }
            }
        } else if (type == "response.failed" || type == "error") {
            if (const auto* err = ev.get("error"); err && err->is_obj()) {
                if (const auto* m = err->get("message"); m && m->is_str()) out.error = m->as_str();
            } else if (const auto* resp = ev.get("response"); resp && resp->is_obj()) {
                if (const auto* err2 = resp->get("error"); err2 && err2->is_obj()) {
                    if (const auto* m = err2->get("message"); m && m->is_str()) out.error = m->as_str();
                }
            } else if (const auto* m = ev.get("message"); m && m->is_str()) {
                out.error = m->as_str();
            }
            if (out.error.empty()) {
                out.error = "Ответ ChatGPT завершился с ошибкой.";
            }
        } else if (const auto* output = ev.get("output"); output && output->is_arr()) {
            // Non-SSE direct JSON fallback
            out.completed = true;
            for (const auto& item : output->arr_val) extract_item(item);
        }
    };

    // Parse SSE lines ("data: ...") or fall back to single JSON document
    bool saw_sse = false;
    size_t pos = 0;
    while (pos < sse_body.size()) {
        size_t eol = sse_body.find('\n', pos);
        if (eol == std::string::npos) eol = sse_body.size();
        std::string line = sse_body.substr(pos, eol - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("data:", 0) == 0) {
            saw_sse = true;
            std::string data = trim_copy(line.substr(5));
            if (!data.empty() && data != "[DONE]") {
                handle_json(data);
            }
        }
        pos = (eol < sse_body.size()) ? eol + 1 : sse_body.size();
    }
    if (!saw_sse) {
        const std::string trimmed = trim_copy(sse_body);
        if (!trimmed.empty() && trimmed.front() == '{') {
            handle_json(trimmed);
        }
    }
    if (out.text.empty() && !fallback_msg_text.empty()) {
        out.text = std::move(fallback_msg_text);
    }
    out.text = trim_copy(out.text);
    return out.error.empty() && (out.completed || !out.text.empty() || !out.tool_calls.empty());
}

json::Value build_realtime_client_secret_body(const std::string& model, const std::string& voice,
                                               bool strict_model) {
    using json::Value;
    if (strict_model && !realtime_probe_model_allowed(model)) return Value::make_null();
    Value body = Value::make_obj();
    Value sess = Value::make_obj();
    sess["type"] = Value::make_str("realtime");
    if (!model.empty()) sess["model"] = Value::make_str(strict_model ? model : canonical_realtime_model(model));
    if (!voice.empty()) {
        Value audio = Value::make_obj();
        Value out = Value::make_obj();
        out["voice"] = Value::make_str(canonical_realtime_voice(voice));
        audio["output"] = std::move(out);
        sess["audio"] = std::move(audio);
    }
    body["session"] = std::move(sess);
    return body;
}

bool parse_realtime_client_secret_response(const std::string& body,
                                           std::string& out_value,
                                           std::string& out_model,
                                           int64_t& out_expires_at) {
    out_value.clear();
    out_model.clear();
    out_expires_at = 0;
    json::Value v;
    if (!json::Parser::parse(body, v) || !v.is_obj()) return false;
    if (const auto* val = v.get("value"); val && val->is_str() && !val->as_str().empty()) {
        out_value = val->as_str();
        if (const auto* exp = v.get("expires_at"); exp && exp->is_num()) out_expires_at = exp->as_i64(0);
    } else if (const auto* cs = v.get("client_secret"); cs && cs->is_obj()) {
        if (const auto* cv = cs->get("value"); cv && cv->is_str() && !cv->as_str().empty()) {
            out_value = cv->as_str();
        }
        if (const auto* exp = cs->get("expires_at"); exp && exp->is_num()) out_expires_at = exp->as_i64(0);
    }
    if (const auto* sess = v.get("session"); sess && sess->is_obj()) {
        if (const auto* m = sess->get("model"); m && m->is_str()) out_model = m->as_str();
    }
    if (out_model.empty()) {
        if (const auto* m = v.get("model"); m && m->is_str()) out_model = m->as_str();
    }
    return !out_value.empty();
}

json::Value build_codex_responses_body(const std::string& model,
                                       const std::string& instructions,
                                       const json::Value& input_items,
                                       const json::Value& tools) {
    using json::Value;
    Value body = Value::make_obj();
    body["model"] = Value::make_str(canonical_model(model));
    body["instructions"] = Value::make_str(instructions);
    body["input"] = input_items.is_arr() ? input_items : Value::make_arr();
    if (tools.is_arr() && !tools.arr_val.empty()) {
        body["tools"] = tools;
        body["tool_choice"] = Value::make_str("auto");
        body["parallel_tool_calls"] = Value::make_bool(true);
    }
    body["store"] = Value::make_bool(false);
    body["stream"] = Value::make_bool(true);
    return body;
}

std::vector<uint8_t> encode_pcm16k_wav(const std::vector<int16_t>& pcm) {
    const size_t n = std::min(pcm.size(), static_cast<size_t>(16000u * 25u));
    const uint32_t data_bytes = static_cast<uint32_t>(n * 2u);
    const uint32_t riff_size = 36u + data_bytes;
    std::vector<uint8_t> wav(44u + data_bytes);
    auto wr32 = [&](size_t off, uint32_t v) {
        wav[off] = static_cast<uint8_t>(v & 0xFF);
        wav[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        wav[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        wav[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };
    auto wr16 = [&](size_t off, uint16_t v) {
        wav[off] = static_cast<uint8_t>(v & 0xFF);
        wav[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };
    std::memcpy(wav.data(), "RIFF", 4);
    wr32(4, riff_size);
    std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
    wr32(16, 16);
    wr16(20, 1);
    wr16(22, 1);
    wr32(24, 16000);
    wr32(28, 32000);
    wr16(32, 2);
    wr16(34, 16);
    std::memcpy(wav.data() + 36, "data", 4);
    wr32(40, data_bytes);
    if (data_bytes > 0) std::memcpy(wav.data() + 44, pcm.data(), data_bytes);
    return wav;
}

std::string build_multipart_wav_body(const std::vector<uint8_t>& wav, const std::string& boundary) {
    std::string out;
    out.reserve(wav.size() + 256);
    out += "--" + boundary + "\r\n";
    out += "Content-Disposition: form-data; name=\"file\"; filename=\"voice.wav\"\r\n";
    out += "Content-Type: audio/wav\r\n\r\n";
    out.append(reinterpret_cast<const char*>(wav.data()), wav.size());
    out += "\r\n--" + boundary + "--\r\n";
    return out;
}

ChatGptOAuthManager::~ChatGptOAuthManager() {
    stop();
}

void ChatGptOAuthManager::init(const std::string& token_path) {
    std::lock_guard<std::mutex> llk(poll_lifecycle_mu_);
    stopping_.store(false);
    std::lock_guard<std::mutex> lk(mu_);
    ++auth_epoch_;
    token_path_ = token_path.empty() ? kDefaultTokenPath : token_path;
    load_locked();
}

void ChatGptOAuthManager::stop() {
    stopping_.store(true);
    {
        std::lock_guard<std::mutex> clk(poll_cv_mu_);
        poll_cancel_.store(true);
    }
    poll_cv_.notify_all();
    std::lock_guard<std::mutex> llk(poll_lifecycle_mu_);
    stop_poll_thread_locked();
}

void ChatGptOAuthManager::stop_poll_thread_locked() {
    {
        std::lock_guard<std::mutex> clk(poll_cv_mu_);
        poll_cancel_.store(true);
    }
    poll_cv_.notify_all();
    if (poll_thread_.joinable()) {
        poll_thread_.join();
    }
    poll_cancel_.store(false);
}

void ChatGptOAuthManager::load_locked() {
    tokens_ = TokenState{};
    const std::string raw = read_small_file(token_path_);
    if (raw.empty()) return;
    json::Value v;
    if (!json::Parser::parse(raw, v) || !v.is_obj()) return;
    if (auto* x = v.get("access_token"); x && x->is_str()) tokens_.access_token = x->as_str();
    if (auto* x = v.get("refresh_token"); x && x->is_str()) tokens_.refresh_token = x->as_str();
    if (auto* x = v.get("id_token"); x && x->is_str()) tokens_.id_token = x->as_str();
    if (auto* x = v.get("account_id"); x && x->is_str()) tokens_.account_id = x->as_str();
    if (auto* x = v.get("email"); x && x->is_str()) tokens_.email = x->as_str();
    if (auto* x = v.get("plan_type"); x && x->is_str()) tokens_.plan_type = x->as_str();
    if (auto* x = v.get("expires_at"); x && x->is_num()) tokens_.expires_at = x->as_i64(0);
    if (tokens_.account_id.empty() && !tokens_.access_token.empty()) {
        JwtClaims c;
        if (parse_jwt_claims(tokens_.access_token, c)) {
            if (!c.account_id.empty()) tokens_.account_id = c.account_id;
            if (tokens_.email.empty() && !c.email.empty()) tokens_.email = c.email;
            if (tokens_.plan_type.empty() && !c.plan_type.empty()) tokens_.plan_type = c.plan_type;
            if (tokens_.expires_at <= 0 && c.exp > 0) tokens_.expires_at = c.exp;
        }
    }
}

bool ChatGptOAuthManager::save_locked() const {
    using json::Value;
    Value v = Value::make_obj();
    v["access_token"] = Value::make_str(tokens_.access_token);
    v["refresh_token"] = Value::make_str(tokens_.refresh_token);
    v["id_token"] = Value::make_str(tokens_.id_token);
    v["account_id"] = Value::make_str(tokens_.account_id);
    v["email"] = Value::make_str(tokens_.email);
    v["plan_type"] = Value::make_str(tokens_.plan_type);
    v["expires_at"] = Value::make_int(tokens_.expires_at);
    const std::string payload = v.dump(2) + "\n";

    // Create parent directory if needed and write atomically with 0600 from creation (zero 0644 window).
    const size_t slash = token_path_.find_last_of('/');
    if (slash != std::string::npos && slash > 0) {
        const std::string dir = token_path_.substr(0, slash);
        ::mkdir(dir.c_str(), 0755);
    }
    const std::string tmp = token_path_ + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    ::fchmod(fd, 0600);
    size_t off = 0;
    bool ok = true;
    while (off < payload.size()) {
        ssize_t n = ::write(fd, payload.data() + off, payload.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        off += static_cast<size_t>(n);
    }
    if (ok && ::fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    if (!ok) {
        ::unlink(tmp.c_str());
        return false;
    }
    if (::rename(tmp.c_str(), token_path_.c_str()) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    ::chmod(token_path_.c_str(), 0600);
    return true;
}

bool ChatGptOAuthManager::is_logged_in() const {
    std::lock_guard<std::mutex> lk(mu_);
    return !tokens_.access_token.empty() || !tokens_.refresh_token.empty();
}

json::Value ChatGptOAuthManager::status_json() const {
    using json::Value;
    std::lock_guard<std::mutex> lk(mu_);
    Value o = Value::make_obj();
    const bool logged = !tokens_.access_token.empty() || !tokens_.refresh_token.empty();
    o["loggedIn"] = Value::make_bool(logged);
    o["email"] = Value::make_str(tokens_.email);
    o["plan"] = Value::make_str(tokens_.plan_type);
    std::string acc_short = tokens_.account_id;
    if (acc_short.size() > 12) acc_short = acc_short.substr(0, 8) + "…";
    o["accountId"] = Value::make_str(acc_short);
    o["expiresAt"] = Value::make_int(tokens_.expires_at);
    o["pending"] = Value::make_bool(poll_pending_);
    o["userCode"] = Value::make_str(poll_pending_ ? poll_user_code_ : "");
    o["verificationUrl"] = Value::make_str(kDeviceVerificationUrl);
    o["pollExpiresAt"] = Value::make_int(poll_pending_ ? poll_expires_at_ : 0);
    o["error"] = Value::make_str(poll_error_);
    o["realtimeState"] = Value::make_str(realtime_state_);
    o["realtimeHint"] = Value::make_str(realtime_hint_);
    return o;
}

void ChatGptOAuthManager::remember_good_proxy(const std::string& target_host, const std::string& ip) {
    if (target_host.empty() || ip.empty()) return;
    std::lock_guard<std::mutex> lk(proxy_mu_);
    last_good_proxy_by_host_[target_host] = CachedHostIp{ip, steady_now_s() + 600};
}

std::vector<std::string> ChatGptOAuthManager::candidate_connect_hosts(const std::string& proxy_mode,
                                                                      const std::string& target_host,
                                                                      const std::atomic<bool>* abort_req) {
    const std::string mode = sanitize_proxy(proxy_mode);
    if (mode == "direct") return {""};
    if (mode != "smart-auto") return {mode};

    std::vector<std::string> out;
    auto add_unique = [&](const std::string& ip) {
        if (std::find(out.begin(), out.end(), ip) == out.end()) out.push_back(ip);
    };

    const int64_t now = steady_now_s();
    std::string cached_good, cached_doh;
    {
        std::lock_guard<std::mutex> lk(proxy_mu_);
        if (auto it = last_good_proxy_by_host_.find(target_host); it != last_good_proxy_by_host_.end() && now < it->second.until) {
            cached_good = it->second.ip;
        }
        if (auto it = doh_cache_by_host_.find(target_host); it != doh_cache_by_host_.end() && now < it->second.until) {
            cached_doh = it->second.ip;
        }
    }
    if (!cached_good.empty()) add_unique(cached_good);

    if (cached_doh.empty() && !(abort_req && abort_req->load())) {
        std::string resolved = query_pereval_doh_ipv4(target_host, abort_req);
        if (!resolved.empty()) {
            std::lock_guard<std::mutex> lk(proxy_mu_);
            doh_cache_by_host_[target_host] = CachedHostIp{resolved, now + 300};
            cached_doh = resolved;
        }
    }
    if (!cached_doh.empty()) add_unique(cached_doh);

    const std::string fast_smart = cached_proxy_address("smart-auto");
    if (!is_loopback_or_private_ip(fast_smart)) add_unique(fast_smart);

    // Verified Smart DNS SNI proxies that carry auth.openai.com, chatgpt.com & api.openai.com
    add_unique("5.175.161.3");     // dns.geohide.ru
    add_unique("153.80.200.170");  // free.pereval.top
    add_unique("");                // direct fallback (VPN / outside Russia)
    return out;
}

bool ChatGptOAuthManager::perform_post(const std::string& url,
                                       const std::string& target_host,
                                       const std::string& proxy_mode,
                                       const std::string& content_type,
                                       const std::string& body,
                                       const std::string& bearer,
                                       const std::string& account_id,
                                       bool sse_accept,
                                       int timeout_ms,
                                       size_t max_body_bytes,
                                       const std::atomic<bool>* abort_req,
                                       int& out_status,
                                       std::string& out_body,
                                       std::string& out_err,
                                       bool single_attempt) {
    out_status = 0;
    out_body.clear();
    out_err.clear();
    const auto candidates = candidate_connect_hosts(proxy_mode, target_host, abort_req);
    for (const auto& ip : candidates) {
        if (abort_req && abort_req->load()) {
            out_err = "Отменено";
            return false;
        }
        HttpClientRequest req;
        req.method = "POST";
        req.url = url;
        req.connect_host = ip;
        req.headers["User-Agent"] = kCodexCliUserAgent;
        req.headers["Content-Type"] = content_type;
        req.headers["Accept"] = sse_accept ? "text/event-stream" : "application/json";
        if (!bearer.empty()) req.headers["Authorization"] = "Bearer " + bearer;
        if (!account_id.empty()) req.headers["chatgpt-account-id"] = account_id;
        if (target_host == "chatgpt.com") {
            req.headers["originator"] = "codex_cli_rs";
        }
        req.body = body;
        req.timeout_ms = timeout_ms;
        req.max_redirects = 0;
        req.max_body_bytes = max_body_bytes;
        req.abort_req = abort_req;

        HttpClientResponse resp = http_perform(req);
        if (abort_req && abort_req->load()) {
            out_err = "Отменено";
            return false;
        }
        if (single_attempt) {
            // Return the first HTTP verdict, including 403, without retrying
            // another route or changing the normal route cache.
            out_status = resp.status_code;
            if (!resp.ok || out_status <= 0) return false;
            out_body = std::move(resp.body);
            return true;
        }
        if (resp.ok && resp.status_code > 0) {
            const bool is_cf_block =
                (resp.status_code == 403) &&
                (resp.body.find("unsupported_country") != std::string::npos ||
                 resp.body.find("Just a moment") != std::string::npos ||
                 resp.body.find("cf-browser-verification") != std::string::npos);
            const bool is_proxy_5xx =
                (resp.status_code == 502 || resp.status_code == 503 || resp.status_code == 504);
            if ((is_cf_block || is_proxy_5xx) && candidates.size() > 1) {
                out_status = resp.status_code;
                out_body = std::move(resp.body);
                out_err = is_cf_block
                    ? ("Регион или Cloudflare заблокировал маршрут (" + (ip.empty() ? "direct" : ip) + ")")
                    : ("Шлюз вернул HTTP " + std::to_string(resp.status_code) + " (" + (ip.empty() ? "direct" : ip) + ")");
                continue;
            }
            if (!ip.empty() && ((resp.status_code >= 200 && resp.status_code < 300) || resp.status_code == 401)) {
                remember_good_proxy(target_host, ip);
            }
            out_status = resp.status_code;
            out_body = std::move(resp.body);
            return true;
        }
        out_err = resp.error.empty() ? "Ошибка сети" : resp.error;
    }
    if (out_err.empty()) out_err = "Не удалось подключиться к серверу OpenAI";
    return false;
}

bool ChatGptOAuthManager::perform_get(const std::string& url,
                                      const std::string& target_host,
                                      const std::string& proxy_mode,
                                      const std::string& bearer,
                                      const std::string& account_id,
                                      int timeout_ms,
                                      size_t max_body_bytes,
                                      const std::atomic<bool>* abort_req,
                                      int& out_status,
                                      std::string& out_body,
                                      std::string& out_err) {
    out_status = 0;
    out_body.clear();
    out_err.clear();
    const auto candidates = candidate_connect_hosts(proxy_mode, target_host, abort_req);
    for (const auto& ip : candidates) {
        if (abort_req && abort_req->load()) {
            out_err = "Отменено";
            return false;
        }
        HttpClientRequest req;
        req.method = "GET";
        req.url = url;
        req.connect_host = ip;
        req.headers["User-Agent"] = kCodexCliUserAgent;
        req.headers["Accept"] = "application/json";
        if (!bearer.empty()) req.headers["Authorization"] = "Bearer " + bearer;
        if (!account_id.empty()) req.headers["chatgpt-account-id"] = account_id;
        if (target_host == "chatgpt.com") {
            req.headers["originator"] = "codex_cli_rs";
        }
        req.timeout_ms = timeout_ms;
        req.max_redirects = 0;
        req.max_body_bytes = max_body_bytes;
        req.abort_req = abort_req;

        HttpClientResponse resp = http_perform(req);
        if (abort_req && abort_req->load()) {
            out_err = "Отменено";
            return false;
        }
        if (resp.ok && resp.status_code > 0) {
            const bool is_cf_block =
                (resp.status_code == 403) &&
                (resp.body.find("unsupported_country") != std::string::npos ||
                 resp.body.find("Just a moment") != std::string::npos ||
                 resp.body.find("cf-browser-verification") != std::string::npos);
            const bool is_proxy_5xx =
                (resp.status_code == 502 || resp.status_code == 503 || resp.status_code == 504);
            if ((is_cf_block || is_proxy_5xx) && candidates.size() > 1) {
                out_status = resp.status_code;
                out_body = std::move(resp.body);
                continue;
            }
            if (!ip.empty() && resp.status_code >= 200 && resp.status_code < 300) {
                remember_good_proxy(target_host, ip);
            }
            out_status = resp.status_code;
            out_body = std::move(resp.body);
            return true;
        }
        out_err = resp.error.empty() ? "Ошибка сети" : resp.error;
    }
    if (out_err.empty()) out_err = "Не удалось подключиться к серверу OpenAI";
    return false;
}

std::vector<std::string> ChatGptOAuthManager::fetch_available_models(const std::string& proxy_mode,
                                                                     const std::atomic<bool>* abort_req) {
    const int64_t now = steady_now_s();
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!cached_catalog_models_.empty() && now < cached_catalog_until_) {
            return cached_catalog_models_;
        }
    }
    std::string tok, acc, err, body;
    if (!ensure_valid_access_token(proxy_mode, tok, acc, err, false, abort_req)) {
        return {};
    }
    int status = 0;
    if (!perform_get(kCodexModelsUrl, "chatgpt.com", proxy_mode, tok, acc,
                     8000, 1024 * 1024, abort_req, status, body, err) ||
        status != 200) {
        LOGW("ChatGptOAuth", "codex/models probe failed (status=%d): %s", status, err.c_str());
        return {};
    }
    auto models = parse_codex_models_catalog(body);
    if (!models.empty()) {
        std::lock_guard<std::mutex> lk(mu_);
        cached_catalog_models_ = models;
        cached_catalog_until_ = steady_now_s() + 1800;
        LOGI("ChatGptOAuth", "Loaded %zu active Codex models from live catalog (primary=%s)",
             models.size(), models.front().c_str());
    }
    return models;
}

bool ChatGptOAuthManager::apply_token_response(const json::Value& tok_json,
                                               uint64_t expected_epoch,
                                               std::string& out_err) {
    if (!tok_json.is_obj()) {
        out_err = "Некорректный ответ токена OpenAI";
        return false;
    }
    const auto* at = tok_json.get("access_token");
    if (!at || !at->is_str() || at->as_str().empty()) {
        out_err = "OpenAI не вернул access_token";
        return false;
    }

    const std::string new_at = at->as_str();
    std::string new_rt, new_it;
    if (const auto* rt = tok_json.get("refresh_token"); rt && rt->is_str() && !rt->as_str().empty()) {
        new_rt = rt->as_str();
    }
    if (const auto* it = tok_json.get("id_token"); it && it->is_str() && !it->as_str().empty()) {
        new_it = it->as_str();
    }
    int64_t exp = 0;
    if (const auto* ei = tok_json.get("expires_in"); ei && ei->is_num() && ei->as_i64(0) > 0) {
        exp = epoch_now() + ei->as_i64(0);
    }
    JwtClaims c_at, c_id;
    parse_jwt_claims(new_at, c_at);
    if (!new_it.empty()) parse_jwt_claims(new_it, c_id);

    std::string log_email, log_plan, log_acc;
    bool saved = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (auth_epoch_ != expected_epoch) {
            out_err = "Сессия авторизации отменена.";
            return false;
        }
        TokenState next = tokens_;
        next.access_token = new_at;
        if (!new_rt.empty()) next.refresh_token = new_rt;
        if (!new_it.empty()) next.id_token = new_it;

        if (!c_at.account_id.empty()) next.account_id = c_at.account_id;
        else if (!c_id.account_id.empty()) next.account_id = c_id.account_id;

        if (!c_id.email.empty()) next.email = c_id.email;
        else if (!c_at.email.empty()) next.email = c_at.email;

        if (!c_at.plan_type.empty()) next.plan_type = c_at.plan_type;
        else if (!c_id.plan_type.empty()) next.plan_type = c_id.plan_type;

        if (c_at.exp > 0) next.expires_at = c_at.exp;
        else if (exp > 0) next.expires_at = exp;
        else next.expires_at = epoch_now() + 3600;

        log_email = next.email;
        log_plan = next.plan_type;
        log_acc = next.account_id;

        tokens_ = std::move(next);
        poll_pending_ = false;
        poll_user_code_.clear();
        poll_error_.clear();
        poll_expires_at_ = 0;
        realtime_state_ = "unknown";
        realtime_hint_.clear();
        realtime_unavail_until_ = 0;
        learned_codex_model_.clear();
        cached_catalog_models_.clear();
        cached_catalog_until_ = 0;
        saved = save_locked();
    }
    if (!saved) {
        LOGW("ChatGptOAuth", "Logged in, but failed to persist token file %s", token_path_.c_str());
    }
    LOGI("ChatGptOAuth", "Logged in (email=%s, plan=%s, account=%.8s...)",
         log_email.c_str(), log_plan.c_str(), log_acc.c_str());
    return true;
}

bool ChatGptOAuthManager::start_device_login(const std::string& proxy_mode,
                                             json::Value& out_info,
                                             std::string& out_err) {
    std::lock_guard<std::mutex> llk(poll_lifecycle_mu_);
    if (stopping_.load()) {
        out_err = "Служба останавливается";
        return false;
    }
    stop_poll_thread_locked();

    auto fail_clear = [&](const std::string& msg) {
        out_err = msg;
        std::lock_guard<std::mutex> lk(mu_);
        poll_pending_ = false;
        poll_user_code_.clear();
        poll_expires_at_ = 0;
        poll_error_ = out_err;
        return false;
    };

    using json::Value;
    Value req_body = Value::make_obj();
    req_body["client_id"] = Value::make_str(kClientId);

    int status = 0;
    std::string resp_body;
    if (!perform_post(kDeviceUserCodeUrl, "auth.openai.com", proxy_mode,
                      "application/json", req_body.dump(-1), "", "", false,
                      12000, 16 * 1024, &stopping_, status, resp_body, out_err)) {
        return fail_clear(out_err);
    }
    if (status != 200) {
        return fail_clear("auth.openai.com вернул HTTP " + std::to_string(status) +
                          (status == 403 ? " (проверьте прокси/Smart DNS или включите Device Code в настройках ChatGPT)" : ""));
    }

    Value j;
    if (!json::Parser::parse(resp_body, j) || !j.is_obj()) {
        return fail_clear("Некорректный JSON от auth.openai.com");
    }
    const std::string device_auth_id = j.get("device_auth_id") ? j.get("device_auth_id")->as_str() : "";
    const std::string user_code = j.get("user_code") ? j.get("user_code")->as_str() : "";
    int interval_sec = 5;
    if (const auto* iv = j.get("interval")) {
        if (iv->is_num()) interval_sec = std::clamp(iv->as_int(5), 5, 30);
        else if (iv->is_str()) interval_sec = std::clamp(std::atoi(iv->as_str().c_str()), 5, 30);
    }
    if (device_auth_id.empty() || user_code.empty()) {
        return fail_clear("OpenAI не выдал код подтверждения устройства");
    }

    const int64_t deadline = epoch_now() + 15 * 60;
    const int64_t steady_deadline = steady_now_s() + 15 * 60;
    uint64_t login_epoch = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        login_epoch = auth_epoch_;
        poll_pending_ = true;
        poll_user_code_ = user_code;
        poll_error_.clear();
        poll_expires_at_ = deadline;
    }

    out_info = Value::make_obj();
    out_info["ok"] = Value::make_bool(true);
    out_info["userCode"] = Value::make_str(user_code);
    out_info["verificationUrl"] = Value::make_str(kDeviceVerificationUrl);
    out_info["intervalSec"] = Value::make_int(interval_sec);
    out_info["expiresAt"] = Value::make_int(deadline);

    poll_cancel_.store(false);
    poll_thread_ = std::thread(&ChatGptOAuthManager::poll_loop, this,
                               device_auth_id, user_code, interval_sec, steady_deadline,
                               sanitize_proxy(proxy_mode), login_epoch);
    LOGI("ChatGptOAuth", "Started device login: code=%s interval=%ds", user_code.c_str(), interval_sec);
    return true;
}

void ChatGptOAuthManager::poll_loop(std::string device_auth_id,
                                    std::string user_code,
                                    int interval_sec,
                                    int64_t deadline_steady_s,
                                    std::string proxy_mode,
                                    uint64_t expected_epoch) {
    using json::Value;
    while (!poll_cancel_.load() && !stopping_.load() && steady_now_s() < deadline_steady_s) {
        {
            std::unique_lock<std::mutex> lk(poll_cv_mu_);
            poll_cv_.wait_for(lk, std::chrono::seconds(interval_sec), [&] {
                return poll_cancel_.load() || stopping_.load();
            });
        }
        if (poll_cancel_.load() || stopping_.load()) return;

        Value req_body = Value::make_obj();
        req_body["device_auth_id"] = Value::make_str(device_auth_id);
        req_body["user_code"] = Value::make_str(user_code);

        int status = 0;
        std::string resp_body, err;
        if (!perform_post(kDeviceTokenUrl, "auth.openai.com", proxy_mode,
                          "application/json", req_body.dump(-1), "", "", false,
                          12000, 16 * 1024, &poll_cancel_, status, resp_body, err)) {
            continue;
        }
        if (status == 403 || status == 404) {
            continue;
        }
        if (status == 200) {
            Value dev;
            if (!json::Parser::parse(resp_body, dev) || !dev.is_obj()) continue;
            const std::string auth_code = dev.get("authorization_code") ? dev.get("authorization_code")->as_str() : "";
            const std::string code_verifier = dev.get("code_verifier") ? dev.get("code_verifier")->as_str() : "";
            if (auth_code.empty() || code_verifier.empty()) {
                std::lock_guard<std::mutex> lk(mu_);
                poll_pending_ = false;
                poll_error_ = "OpenAI не вернул authorization_code";
                return;
            }
            const std::string form =
                "grant_type=authorization_code"
                "&code=" + url_encode(auth_code) +
                "&redirect_uri=" + url_encode(kDeviceRedirectUri) +
                "&client_id=" + url_encode(kClientId) +
                "&code_verifier=" + url_encode(code_verifier);
            int tok_status = 0;
            std::string tok_body, tok_err;
            if (!perform_post(kOAuthTokenUrl, "auth.openai.com", proxy_mode,
                              "application/x-www-form-urlencoded", form, "", "", false,
                              15000, 32 * 1024, &poll_cancel_, tok_status, tok_body, tok_err)) {
                std::lock_guard<std::mutex> lk(mu_);
                poll_pending_ = false;
                poll_error_ = "Ошибка обмена токена: " + tok_err;
                return;
            }
            if (tok_status != 200) {
                std::lock_guard<std::mutex> lk(mu_);
                poll_pending_ = false;
                poll_error_ = "Обмен токена отклонён (HTTP " + std::to_string(tok_status) + ")";
                return;
            }
            Value tj;
            if (!json::Parser::parse(tok_body, tj) || !apply_token_response(tj, expected_epoch, tok_err)) {
                std::lock_guard<std::mutex> lk(mu_);
                poll_pending_ = false;
                poll_error_ = tok_err.empty() ? "Не удалось разобрать токен OpenAI" : tok_err;
                return;
            }
            return;
        }
        std::lock_guard<std::mutex> lk(mu_);
        poll_pending_ = false;
        poll_error_ = "Авторизация прервана (HTTP " + std::to_string(status) + ")";
        return;
    }

    if (!poll_cancel_.load() && !stopping_.load()) {
        std::lock_guard<std::mutex> lk(mu_);
        if (poll_pending_) {
            poll_pending_ = false;
            poll_error_ = "Время действия кода истекло. Запустите вход заново.";
        }
    }
}

void ChatGptOAuthManager::cancel_device_login() {
    std::lock_guard<std::mutex> llk(poll_lifecycle_mu_);
    stop_poll_thread_locked();
    std::lock_guard<std::mutex> lk(mu_);
    poll_pending_ = false;
    poll_user_code_.clear();
    poll_error_.clear();
    poll_expires_at_ = 0;
}

void ChatGptOAuthManager::logout() {
    std::lock_guard<std::mutex> llk(poll_lifecycle_mu_);
    stop_poll_thread_locked();
    std::lock_guard<std::mutex> lk(mu_);
    ++auth_epoch_;
    tokens_ = TokenState{};
    poll_pending_ = false;
    poll_user_code_.clear();
    poll_error_.clear();
    poll_expires_at_ = 0;
    realtime_state_ = "unknown";
    realtime_hint_.clear();
    realtime_unavail_until_ = 0;
    learned_codex_model_.clear();
    cached_catalog_models_.clear();
    cached_catalog_until_ = 0;
    ::unlink(token_path_.c_str());
    LOGI("ChatGptOAuth", "Logged out and cleared OAuth tokens");
}

bool ChatGptOAuthManager::ensure_valid_access_token(const std::string& proxy_mode,
                                                    std::string& out_access_token,
                                                    std::string& out_account_id,
                                                    std::string& out_err,
                                                    bool force_refresh,
                                                    const std::atomic<bool>* abort_req) {
    out_access_token.clear();
    out_account_id.clear();
    out_err.clear();

    std::lock_guard<std::mutex> rlk(refresh_mu_);
    std::string refresh_tok;
    uint64_t expected_epoch = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        expected_epoch = auth_epoch_;
        const int64_t now = epoch_now();
        if (!force_refresh && !tokens_.access_token.empty() &&
            (tokens_.expires_at == 0 || now + 120 < tokens_.expires_at)) {
            out_access_token = tokens_.access_token;
            out_account_id = tokens_.account_id;
            return true;
        }
        refresh_tok = tokens_.refresh_token;
        if (refresh_tok.empty()) {
            if (!force_refresh && !tokens_.access_token.empty()) {
                out_access_token = tokens_.access_token;
                out_account_id = tokens_.account_id;
                return true;
            }
            out_err = "Выполните вход в ChatGPT (OAuth) в веб-панели.";
            return false;
        }
    }

    const std::string form =
        "grant_type=refresh_token"
        "&refresh_token=" + url_encode(refresh_tok) +
        "&client_id=" + url_encode(kClientId);
    int status = 0;
    std::string body, err;
    if (!perform_post(kOAuthTokenUrl, "auth.openai.com", proxy_mode,
                      "application/x-www-form-urlencoded", form, "", "", false,
                      15000, 32 * 1024, abort_req, status, body, err)) {
        out_err = "Не удалось обновить токен ChatGPT: " + err;
        return false;
    }
    if (status != 200) {
        out_err = "Сессия ChatGPT истекла (HTTP " + std::to_string(status) + "). Выполните вход заново.";
        return false;
    }
    json::Value tj;
    if (!json::Parser::parse(body, tj) || !apply_token_response(tj, expected_epoch, out_err)) {
        if (out_err.empty()) out_err = "Ошибка разбора обновлённого токена ChatGPT";
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (auth_epoch_ != expected_epoch) {
            out_err = "Выполните вход в ChatGPT (OAuth) в веб-панели.";
            return false;
        }
        out_access_token = tokens_.access_token;
        out_account_id = tokens_.account_id;
    }
    return !out_access_token.empty();
}

void ChatGptOAuthManager::mark_realtime_unavailable(const std::string& reason) {
    std::lock_guard<std::mutex> lk(mu_);
    realtime_state_ = "fallback";
    realtime_hint_ = reason;
    realtime_unavail_until_ = steady_now_s() + 300; // retry Realtime after 5 minutes
}

void ChatGptOAuthManager::reset_realtime_availability() {
    std::lock_guard<std::mutex> lk(mu_);
    realtime_state_ = "unknown";
    realtime_hint_.clear();
    realtime_unavail_until_ = 0;
    learned_codex_model_.clear();
}

bool ChatGptOAuthManager::mint_realtime_ephemeral_key(const std::string& requested_model,
                                                      const std::string& voice,
                                                      const std::string& proxy_mode,
                                                      std::string& out_key,
                                                      std::string& out_effective_model,
                                                      std::vector<std::string>& out_connect_hosts,
                                                      std::string& out_err,
                                                      const std::atomic<bool>* abort_req,
                                                      bool strict_model) {
    const auto models = realtime_model_attempts(requested_model, strict_model);
    out_key.clear();
    out_effective_model.clear();
    out_connect_hosts.clear();
    out_err.clear();

    if (models.empty()) {
        out_err = "invalid_model";
        return false;
    }
    if (!strict_model) {
        std::lock_guard<std::mutex> lk(mu_);
        if (realtime_unavail_until_ > steady_now_s()) {
            out_err = realtime_hint_.empty() ? "Realtime voice временно в режиме Codex fallback" : realtime_hint_;
            return false;
        }
    }

    const std::string clean_voice = canonical_realtime_voice(voice);
    for (size_t i = 0; i < models.size(); ++i) {
        const auto& model = models[i];
        const std::string payload = model.empty() ? "{}" :
            build_realtime_client_secret_body(model, clean_voice, strict_model).dump(-1);
        for (int attempt = 0; attempt < (strict_model ? 1 : 2); ++attempt) {
            std::string tok, acc;
            if (strict_model) {
                // Refreshing credentials also resets Realtime availability.
                // A diagnostic must not refresh or otherwise alter the login.
                std::lock_guard<std::mutex> lk(mu_);
                if (tokens_.access_token.empty() || (tokens_.expires_at && tokens_.expires_at <= epoch_now())) {
                    out_err = "auth_required";
                    return false;
                }
                tok = tokens_.access_token;
                acc = tokens_.account_id;
            } else if (!ensure_valid_access_token(proxy_mode, tok, acc, out_err, attempt == 1, abort_req)) {
                return false;
            }
            int status = 0;
            std::string resp_body;
            if (!perform_post(kCodexRealtimeClientSecretsUrl, "api.openai.com", proxy_mode,
                              "application/json", payload, tok, acc, false,
                              10000, 32 * 1024, abort_req, status, resp_body, out_err, strict_model)) {
                if (strict_model) {
                    out_err = status > 0 ? "HTTP " + std::to_string(status) :
                              (abort_req && abort_req->load() ? "cancelled" : "transport_error");
                }
                return false;
            }
            if (!strict_model && status == 401 && attempt == 0) continue;
            if (status == 200 || status == 201) {
                std::string ek, server_model;
                int64_t exp = 0;
                if (parse_realtime_client_secret_response(resp_body, ek, server_model, exp)) {
                    if (!resolve_realtime_mint_model(model, server_model, strict_model, out_effective_model)) {
                        out_err = "model_mismatch";
                        return false;
                    }
                    out_key = std::move(ek);
                    out_connect_hosts = candidate_connect_hosts(proxy_mode, "api.openai.com", abort_req);
                    if (!strict_model) {
                        std::lock_guard<std::mutex> lk(mu_);
                        realtime_state_ = "ready";
                        realtime_hint_.clear();
                        realtime_unavail_until_ = 0;
                    }
                    return true;
                }
                if (strict_model) {
                    out_err = "invalid_response";
                    return false;
                }
                out_err = "ChatGPT вернул client_secrets без ключа ek_";
                break;
            }
            if (strict_model) {
                out_err = "HTTP " + std::to_string(status);
                return false;
            }
            if ((status == 400 || status == 404 || status == 422) && i + 1 < models.size()) {
                break; // try next fallback payload shape
            }
            out_err = "ChatGPT Realtime client_secrets HTTP " + std::to_string(status);
            if (status == 403 || status == 404 || status == 400 || status == 422) {
                mark_realtime_unavailable(out_err);
            }
            return false;
        }
    }

    if (out_err.empty()) out_err = "Realtime client_secrets недоступен";
    if (!strict_model) mark_realtime_unavailable(out_err);
    return false;
}

bool ChatGptOAuthManager::transcribe_16k_pcm(const std::vector<int16_t>& pcm,
                                             const std::string& proxy_mode,
                                             std::string& out_text,
                                             std::string& out_err,
                                             const std::atomic<bool>* abort_req) {
    out_text.clear();
    out_err.clear();
    if (pcm.empty()) return true;

    const auto wav = encode_pcm16k_wav(pcm);
    const std::string boundary = "----OpenStationVoiceBoundary9a7c3f";
    const std::string mp_body = build_multipart_wav_body(wav, boundary);
    const std::string ctype = "multipart/form-data; boundary=" + boundary;

    for (int attempt = 0; attempt < 2; ++attempt) {
        std::string tok, acc;
        if (!ensure_valid_access_token(proxy_mode, tok, acc, out_err, attempt == 1, abort_req)) {
            return false;
        }
        int status = 0;
        std::string resp_body;
        if (!perform_post(kTranscribeUrl, "chatgpt.com", proxy_mode,
                          ctype, mp_body, tok, acc, false,
                          12000, 64 * 1024, abort_req, status, resp_body, out_err)) {
            return false;
        }
        if (status == 401 && attempt == 0) continue;
        if (status != 200) {
            out_err = "ChatGPT transcribe HTTP " + std::to_string(status);
            return false;
        }
        json::Value v;
        if (json::Parser::parse(resp_body, v) && v.is_obj()) {
            if (const auto* t = v.get("text"); t && t->is_str()) {
                out_text = trim_copy(t->as_str());
                return true;
            }
        }
        out_err = "Пустой ответ распознавания речи ChatGPT";
        return false;
    }
    return false;
}

bool ChatGptOAuthManager::run_voice_turn(const std::string& model,
                                         const std::string& proxy_mode,
                                         const std::string& instructions,
                                         const std::vector<ContextTurn>& history,
                                         const std::string& user_text,
                                         const json::Value& tools,
                                         const ToolExecutor& execute_tool,
                                         const PartialTextCb& on_partial,
                                         std::string& out_answer,
                                         std::string& out_err,
                                         const std::atomic<bool>* abort_req) {
    out_answer.clear();
    out_err.clear();
    using json::Value;

    Value input = Value::make_arr();
    // Keep last 12 turns of context to stay crisp and low-latency
    const size_t start_i = history.size() > 12 ? history.size() - 12 : 0;
    for (size_t i = start_i; i < history.size(); ++i) {
        if (history[i].text.empty()) continue;
        Value msg = Value::make_obj();
        msg["type"] = Value::make_str("message");
        const bool is_user = (history[i].role == "user");
        msg["role"] = Value::make_str(is_user ? "user" : "assistant");
        Value content = Value::make_arr();
        Value part = Value::make_obj();
        part["type"] = Value::make_str(is_user ? "input_text" : "output_text");
        part["text"] = Value::make_str(history[i].text);
        content.push(std::move(part));
        msg["content"] = std::move(content);
        input.push(std::move(msg));
    }
    {
        Value umsg = Value::make_obj();
        umsg["type"] = Value::make_str("message");
        umsg["role"] = Value::make_str("user");
        Value content = Value::make_arr();
        Value part = Value::make_obj();
        part["type"] = Value::make_str("input_text");
        part["text"] = Value::make_str(user_text);
        content.push(std::move(part));
        umsg["content"] = std::move(content);
        input.push(std::move(umsg));
    }

    std::string active_model = canonical_model(model);
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!learned_codex_model_.empty() && is_retired_codex_model(trim_copy(model))) {
            active_model = learned_codex_model_;
        }
    }

    // Prevent runaway tool loops while still allowing multi-device Zigbee/HA turns.
    constexpr int kMaxCodexRounds = 10;
    std::map<std::string, int> seen_tool_calls;
    for (int round = 0; round < kMaxCodexRounds; ++round) {
        if (abort_req && abort_req->load()) {
            out_err = "Отменено";
            return false;
        }
        const bool final_synth_round = (round == kMaxCodexRounds - 1);

        auto post_responses_for_model = [&](const std::string& candidate_model,
                                            int& out_st,
                                            std::string& out_resp) -> bool {
            const Value active_tools = final_synth_round ? Value::make_arr() : tools;
            const std::string active_instr = final_synth_round
                ? (instructions + "\nДай краткий итоговый ответ пользователю по-русски на основе уже выполненных вызовов инструментов, больше ничего не вызывай.")
                : instructions;
            Value req_json = build_codex_responses_body(candidate_model, active_instr, input, active_tools);
            req_json["model"] = Value::make_str(candidate_model);
            const std::string req_str = req_json.dump(-1);
            for (int attempt = 0; attempt < 2; ++attempt) {
                std::string tok, acc;
                if (!ensure_valid_access_token(proxy_mode, tok, acc, out_err, attempt == 1, abort_req)) {
                    return false;
                }
                if (!perform_post(kCodexResponsesUrl, "chatgpt.com", proxy_mode,
                                  "application/json", req_str, tok, acc, true,
                                  45000, 512 * 1024, abort_req, out_st, out_resp, out_err)) {
                    return false;
                }
                if (out_st == 401 && attempt == 0) continue;
                return true;
            }
            return false;
        };

        int status = 0;
        std::string resp_body;
        if (!post_responses_for_model(active_model, status, resp_body)) {
            return false;
        }

        // Automatic self-healing when OpenAI retires a Codex model slug or restricts a tier:
        // fetch the account's live /backend-api/codex/models catalog and retry transparently.
        if (status == 400 || status == 404 || status == 422) {
            const std::string first_detail = extract_codex_http_error(resp_body);
            LOGW("ChatGptOAuth", "codex/responses HTTP %d for model '%s': %s (raw=%.200s)",
                 status, active_model.c_str(), first_detail.c_str(), resp_body.c_str());

            std::vector<std::string> fallbacks = fetch_available_models(proxy_mode, abort_req);
            for (const char* builtin : {"gpt-6.2-sol", "gpt-6.3-astra", "gpt-6-luna", "gpt-5.6-luna"}) {
                if (std::find(fallbacks.begin(), fallbacks.end(), builtin) == fallbacks.end()) {
                    fallbacks.emplace_back(builtin);
                }
            }
            int tried_fallbacks = 0;
            for (const auto& fb_model : fallbacks) {
                if (fb_model.empty() || fb_model == active_model) continue;
                if (abort_req && abort_req->load()) {
                    out_err = "Отменено";
                    return false;
                }
                int fb_status = 0;
                std::string fb_body;
                if (!post_responses_for_model(fb_model, fb_status, fb_body)) {
                    return false;
                }
                status = fb_status;
                resp_body = std::move(fb_body);
                if (status == 200) {
                    LOGI("ChatGptOAuth", "Recovered from HTTP 400 by switching Codex model '%s' -> '%s'",
                         active_model.c_str(), fb_model.c_str());
                    active_model = fb_model;
                    std::lock_guard<std::mutex> lk(mu_);
                    learned_codex_model_ = fb_model;
                    break;
                }
                if ((status != 400 && status != 404 && status != 422) || ++tried_fallbacks >= 3) {
                    break;
                }
            }
        }

        if (status == 401 || status == 403) {
            out_err = "ChatGPT отклонил токен (HTTP " + std::to_string(status) + "). Выполните повторный вход в веб-панели.";
            return false;
        }
        if (status == 429) {
            out_err = "Исчерпан лимит подписки ChatGPT. Попробуйте чуть позже.";
            return false;
        }
        if (status != 200) {
            const std::string detail = extract_codex_http_error(resp_body);
            out_err = "ChatGPT вернул ошибку HTTP " + std::to_string(status) +
                      (detail.empty() ? "." : (": " + detail));
            LOGW("ChatGptOAuth", "codex/responses HTTP %d: %.240s", status, resp_body.c_str());
            return false;
        }

        CodexTurnResult parsed;
        if (!parse_codex_sse(resp_body, parsed)) {
            out_err = parsed.error.empty() ? "Не удалось разобрать ответ ChatGPT." : parsed.error;
            return false;
        }

        if (!parsed.tool_calls.empty() && execute_tool && !final_synth_round) {
            for (const auto& tc : parsed.tool_calls) {
                if (abort_req && abort_req->load()) return false;
                Value call_item = Value::make_obj();
                call_item["type"] = Value::make_str("function_call");
                call_item["call_id"] = Value::make_str(tc.call_id);
                call_item["name"] = Value::make_str(tc.name);
                call_item["arguments"] = Value::make_str(tc.arguments);
                input.push(std::move(call_item));

                const std::string sig = tc.name + "|" + trim_copy(tc.arguments);
                const int dup_count = ++seen_tool_calls[sig];
                Value tool_res = Value::make_obj();
                if (dup_count >= 3) {
                    LOGW("ChatGptOAuth", "Blocked repeated tool call (%dx): %s", dup_count, tc.name.c_str());
                    tool_res["ok"] = Value::make_bool(false);
                    tool_res["error"] = Value::make_str("duplicate_tool_call");
                    tool_res["hint"] = Value::make_str("Этот инструмент уже вызывался с такими же аргументами. Остановись и ответь пользователю кратко.");
                } else {
                    Value args_obj = Value::make_obj();
                    if (!tc.arguments.empty()) {
                        json::Value p;
                        if (json::Parser::parse(tc.arguments, p) && p.is_obj()) args_obj = std::move(p);
                    }
                    LOGI("ChatGptOAuth", "Tool call [%s] (r%d): %s", tc.call_id.c_str(), round + 1, tc.name.c_str());
                    tool_res = execute_tool(tc.name, args_obj, abort_req);
                }
                // Extract live screen image (e.g. look_at_screen) and attach as input_image
                std::string img_b64, img_mime;
                if (tool_res.is_obj()) {
                    if (const auto* b = tool_res.get("__liveImageB64"); b && b->is_str()) img_b64 = b->as_str();
                    if (const auto* m = tool_res.get("__liveImageMime"); m && m->is_str()) img_mime = m->as_str();
                    tool_res.obj_val.erase("__liveImageB64");
                    tool_res.obj_val.erase("__liveImageMime");
                }
                std::string out_str = tool_res.dump(-1);
                if (out_str.size() > 12000) {
                    size_t n = 12000;
                    while (n > 0 && (static_cast<unsigned char>(out_str[n]) & 0xC0) == 0x80) --n;
                    out_str.resize(n);
                }

                Value out_item = Value::make_obj();
                out_item["type"] = Value::make_str("function_call_output");
                out_item["call_id"] = Value::make_str(tc.call_id);
                out_item["output"] = Value::make_str(out_str);
                input.push(std::move(out_item));

                if (!img_b64.empty() && img_b64.size() <= 512 * 1024) {
                    Value imsg = Value::make_obj();
                    imsg["type"] = Value::make_str("message");
                    imsg["role"] = Value::make_str("user");
                    Value icontent = Value::make_arr();
                    Value ipart = Value::make_obj();
                    ipart["type"] = Value::make_str("input_image");
                    ipart["image_url"] = Value::make_str(
                        "data:" + (img_mime.empty() ? std::string("image/jpeg") : img_mime) + ";base64," + img_b64);
                    icontent.push(std::move(ipart));
                    imsg["content"] = std::move(icontent);
                    input.push(std::move(imsg));
                }
            }
            continue;
        }

        out_answer = parsed.text;
        if (on_partial && !out_answer.empty()) on_partial(out_answer);
        if (out_answer.empty()) {
            out_answer = "Готово.";
        }
        return true;
    }

    out_err = "Слишком много вызовов инструментов за один запрос.";
    return false;
}

} // namespace chatgpt_oauth
} // namespace openstation
