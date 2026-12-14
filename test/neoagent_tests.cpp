#include <catch2/catch_test_macros.hpp>

#include "neoagent/acp/acp_server.hpp"
#include "neoagent/config/settings.hpp"
#include "neoagent/core/goal.hpp"
#include "neoagent/core/plan_mode.hpp"
#include "neoagent/core/query_engine.hpp"
#include "neoagent/net/http_client.hpp"
#include "neoagent/net/sse_parser.hpp"
#include "neoagent/providers/provider.hpp"
#include "neoagent/sandbox/sandbox.hpp"
#include "neoagent/tools/tool.hpp"
#include "neoagent/tui/completer.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <vector>

namespace {

class MockHttpClient final : public neoagent::net::HttpClient {
 public:
  std::string next_body;
  int next_status = 200;

  neoagent::net::HttpResponse get(std::string_view,
                                  const neoagent::net::HttpRequestOptions&,
                                  std::stop_token) const override {
    return {.status_code = next_status, .body = next_body};
  }

  neoagent::net::HttpResponse post(std::string_view,
                                   std::string_view,
                                   const neoagent::net::HttpRequestOptions&,
                                   std::stop_token) const override {
    return {.status_code = next_status, .body = next_body};
  }
};

class MockProvider final : public neoagent::providers::ModelProvider {
 public:
  std::string id() const override { return "mock"; }

  bool stream(const neoagent::providers::ModelRequest&,
              const neoagent::providers::StreamEventCallback& on_event,
              std::stop_token) override {
    if (on_event) {
      neoagent::core::StreamEvent e1;
      e1.type = neoagent::core::StreamEventType::TextDelta;
      e1.text = "Hello from NeoAgent mock provider!";
      on_event(e1);

      neoagent::core::StreamEvent u;
      u.type = neoagent::core::StreamEventType::Usage;
      u.usage.input_tokens = 10;
      u.usage.output_tokens = 8;
      on_event(u);

      neoagent::core::StreamEvent stop;
      stop.type = neoagent::core::StreamEventType::MessageStop;
      stop.stop_reason = "end_turn";
      on_event(stop);
    }
    return true;
  }
};

}  // namespace

TEST_CASE("SSE parser handles fragmented chunks and multiline data", "[net][sse]") {
  neoagent::net::SseParser parser;
  std::vector<neoagent::net::SseEvent> events;
  auto cb = [&](const neoagent::net::SseEvent& ev) { events.push_back(ev); };

  parser.feed(": keepalive\r\nevent: message_delta\r\nda", cb);
  parser.feed("ta: line1\ndata: line2\n\n", cb);
  parser.feed("data: final", cb);
  parser.flush(cb);

  REQUIRE(events.size() == 2);
  CHECK(events[0].event == "message_delta");
  CHECK(events[0].data == "line1\nline2");
  CHECK(events[1].data == "final");
}

TEST_CASE("Provider wire payloads respect Anthropic and OpenAI compat matrix", "[providers]") {
  neoagent::providers::ModelRequest req;
  req.model = "deepseek-reasoner";
  req.system_prompt = "You are helpful.";
  neoagent::core::Message m;
  m.role = neoagent::core::Role::Assistant;
  m.blocks.push_back(neoagent::core::ContentBlock::make_thinking("step 1"));
  m.blocks.push_back(neoagent::core::ContentBlock::make_text("done"));
  req.messages.push_back(m);

  auto anthropic = neoagent::providers::build_anthropic_payload(req);
  CHECK(anthropic["model"] == "deepseek-reasoner");
  CHECK(anthropic["system"] == "You are helpful.");
  CHECK(anthropic["stream"] == true);

  auto deepseek = neoagent::providers::build_openai_payload(req, "deepseek");
  CHECK(deepseek.contains("stream_options"));
  CHECK(deepseek["messages"][1]["reasoning_content"] == "step 1");

  auto groq = neoagent::providers::build_openai_payload(req, "groq");
  CHECK_FALSE(groq.contains("stream_options"));
}

TEST_CASE("GoalManager state machine enforces turns, budget, and 3-turn blocked audit", "[goal]") {
  neoagent::core::GoalManager gm;
  gm.set_objective("Build NeoAgent", 5, 1000);
  CHECK(gm.state().is_active());
  CHECK(gm.should_auto_continue(false, false));
  CHECK_FALSE(gm.should_auto_continue(true, false));  // suppressed in Plan Mode
  CHECK_FALSE(gm.should_auto_continue(false, true));  // suppressed when aborted

  gm.record_turn(200);
  CHECK(gm.state().turns_executed == 1);
  CHECK(gm.state().tokens_used == 200);

  CHECK_FALSE(gm.record_blocked("blocker 1"));
  CHECK_FALSE(gm.record_blocked("blocker 2"));
  CHECK(gm.record_blocked("blocker 3"));
  CHECK(gm.state().status == neoagent::core::GoalStatus::Blocked);
  CHECK_FALSE(gm.should_auto_continue(false, false));

  gm.resume();
  CHECK(gm.state().is_active());
  gm.mark_complete("all tests pass");
  CHECK(gm.state().status == neoagent::core::GoalStatus::Complete);
}

TEST_CASE("PlanMode restricts writes to plan file only and restores mode on exit", "[plan]") {
  const auto tmp = std::filesystem::temp_directory_path() / "neoagent_plan_test";
  std::filesystem::remove_all(tmp);
  neoagent::core::PermissionContext perm;
  perm.mode = neoagent::core::PermissionMode::AcceptEdits;
  perm.on_ask = [](const neoagent::core::PermissionRequest& req) {
    neoagent::core::PermissionResponse r;
    r.approved = req.is_plan_exit;
    r.next_mode = neoagent::core::PermissionMode::AcceptEdits;
    return r;
  };

  auto plan_file = neoagent::core::PlanModeController::enter(perm, tmp, "sess1");
  CHECK(perm.mode == neoagent::core::PermissionMode::Plan);
  CHECK(perm.evaluate("FileRead", true, "src/main.cpp") ==
        neoagent::core::PermissionDecision::Allow);
  CHECK(perm.evaluate("FileWrite", false, (tmp / "other.cpp").string()) ==
        neoagent::core::PermissionDecision::Deny);
  CHECK(perm.evaluate("FileWrite", false, plan_file.string()) ==
        neoagent::core::PermissionDecision::Allow);

  auto exit_res = neoagent::core::PlanModeController::exit(perm);
  CHECK(exit_res.approved);
  CHECK(perm.mode == neoagent::core::PermissionMode::AcceptEdits);
  std::filesystem::remove_all(tmp);
}

TEST_CASE("Built-in file and web search tools work end-to-end", "[tools]") {
  const auto tmp = std::filesystem::temp_directory_path() / "neoagent_tools_test";
  std::filesystem::remove_all(tmp);
  std::filesystem::create_directories(tmp);

  neoagent::tools::ToolRegistry reg;
  reg.register_builtins();
  neoagent::config::Settings settings;
  settings.web_search_adapter = "bing";
  auto mock_http = std::make_shared<MockHttpClient>();
  mock_http->next_body =
      R"(<html><body><h2><a href="https://example.com/rtxui">RTXUI Repo</a></h2></body></html>)";

  neoagent::tools::ToolExecutionContext ctx;
  ctx.working_dir = tmp;
  ctx.settings = &settings;
  ctx.http = mock_http;

  auto w = reg.find("FileWrite")->execute({{"path", "hello.txt"}, {"content", "hello world\n"}}, ctx);
  CHECK_FALSE(w.is_error);

  auto e = reg.find("FileEdit")->execute(
      {{"path", "hello.txt"}, {"old_string", "world"}, {"new_string", "NeoAgent"}}, ctx);
  CHECK_FALSE(e.is_error);
  CHECK(e.diff_preview.find("+NeoAgent") != std::string::npos);

  auto r = reg.find("FileRead")->execute({{"path", "hello.txt"}}, ctx);
  CHECK_FALSE(r.is_error);
  CHECK(r.output.find("hello NeoAgent") != std::string::npos);

  auto ws = reg.find("WebSearch")->execute({{"query", "RTXUI"}}, ctx);
  CHECK_FALSE(ws.is_error);
  CHECK(ws.output.find("https://example.com/rtxui") != std::string::npos);

  std::filesystem::remove_all(tmp);
}

TEST_CASE("ACP server handles initialize, session/new, and session/prompt over ndjson", "[acp]") {
  const auto tmp = std::filesystem::temp_directory_path() / "neoagent_acp_test";
  std::filesystem::create_directories(tmp);

  std::istringstream input;
  std::ostringstream output;
  neoagent::config::Settings settings;
  neoagent::acp::AcpServer server(
      tmp, settings, input, output,
      [](const neoagent::config::Settings&) { return std::make_unique<MockProvider>(); });

  server.handle_message({{"jsonrpc", "2.0"},
                         {"id", 1},
                         {"method", "initialize"},
                         {"params", {{"protocolVersion", 1}}}});
  server.handle_message({{"jsonrpc", "2.0"},
                         {"id", 2},
                         {"method", "session/new"},
                         {"params", {{"cwd", tmp.string()}}}});

  std::istringstream lines(output.str());
  std::string l1, l2;
  std::getline(lines, l1);
  std::getline(lines, l2);
  auto r1 = nlohmann::json::parse(l1);
  auto r2 = nlohmann::json::parse(l2);
  CHECK(r1["result"]["protocolVersion"] == 1);
  REQUIRE(r2["result"].contains("sessionId"));
  const std::string sid = r2["result"]["sessionId"].get<std::string>();

  output.str("");
  server.handle_message(
      {{"jsonrpc", "2.0"},
       {"id", 3},
       {"method", "session/prompt"},
       {"params",
        {{"sessionId", sid},
         {"prompt", nlohmann::json::array({{{"type", "text"}, {"text", "hi"}}})}}}});

  const std::string prompt_out = output.str();
  CHECK(prompt_out.find("agent_message_chunk") != std::string::npos);
  CHECK(prompt_out.find("Hello from NeoAgent mock provider!") != std::string::npos);
  CHECK(prompt_out.find("\"stopReason\":\"end_turn\"") != std::string::npos);

  std::filesystem::remove_all(tmp);
}

TEST_CASE("Cross-platform sandbox executes commands and allows writes only in working_dir",
          "[sandbox]") {
  const auto tmp = std::filesystem::temp_directory_path() / "neoagent_sandbox_cwd_test";
  std::filesystem::remove_all(tmp);
  std::filesystem::create_directories(tmp);

  neoagent::sandbox::SandboxPolicy policy;
  policy.enabled = true;
  policy.working_dir = tmp.string();
  policy.timeout_ms = 5000;

  auto res = neoagent::sandbox::SandboxRunner::run_shell(
      "echo neoagent_sandbox_ok > inside.txt", policy);
  CHECK(res.error.empty());
  CHECK(res.exit_code == 0);
  CHECK(std::filesystem::exists(tmp / "inside.txt"));

  // FileWrite tool must also enforce working_dir boundary when sandbox is enabled
  neoagent::tools::ToolRegistry reg;
  reg.register_builtins();
  neoagent::config::Settings settings;
  settings.sandbox_enabled = true;
  neoagent::tools::ToolExecutionContext ctx;
  ctx.working_dir = tmp;
  ctx.settings = &settings;

  auto ok_w = reg.find("FileWrite")->execute({{"path", "allowed.txt"}, {"content", "ok"}}, ctx);
  CHECK_FALSE(ok_w.is_error);

  auto blocked_w =
      reg.find("FileWrite")->execute({{"path", "../escaped_outside.txt"}, {"content", "no"}}, ctx);
  CHECK(blocked_w.is_error);
  CHECK_FALSE(std::filesystem::exists(tmp.parent_path() / "escaped_outside.txt"));

  std::filesystem::remove_all(tmp);
}

TEST_CASE("SlashCompleter suggests top-level commands and provider/mode arguments", "[tui][completer]") {
  auto settings = neoagent::config::load_settings(std::filesystem::temp_directory_path());

  auto all = neoagent::tui::SlashCompleter::complete("/", settings);
  REQUIRE(all.size() >= 5);

  auto filtered = neoagent::tui::SlashCompleter::complete("/pr", settings);
  REQUIRE(filtered.size() == 1);
  CHECK(filtered[0].display == "/provider");
  CHECK(filtered[0].insert_text == "/provider ");
  CHECK(filtered[0].needs_more_args);

  auto providers = neoagent::tui::SlashCompleter::complete("/provider deep", settings);
  REQUIRE(providers.size() == 1);
  CHECK(providers[0].insert_text == "/provider deepseek");

  auto modes = neoagent::tui::SlashCompleter::complete("/mode pl", settings);
  REQUIRE(modes.size() == 1);
  CHECK(modes[0].insert_text == "/mode plan");

  CHECK(neoagent::tui::SlashCompleter::complete("hello", settings).empty());
}

TEST_CASE("SessionStorage lists summaries, resolves prefixes, and resumes session", "[session][resume]") {
  const auto tmp = std::filesystem::temp_directory_path() / "neoagent_resume_test";
  std::filesystem::remove_all(tmp);
  std::filesystem::create_directories(tmp);
#ifdef _WIN32
  _putenv_s("NEOAGENT_HOME", (tmp / ".neoagent").string().c_str());
#else
  setenv("NEOAGENT_HOME", (tmp / ".neoagent").string().c_str(), 1);
#endif

  neoagent::config::Settings settings;
  neoagent::core::QueryEngine eng1(tmp, settings, nullptr, std::make_unique<MockProvider>());
  eng1.goal().set_objective("Verify resume persistence");
  auto r1 = eng1.submit_prompt("First prompt for resume test");
  CHECK(r1.error.empty());
  const std::string sid = eng1.session_id();

  auto summaries = eng1.storage().list_session_summaries(10);
  REQUIRE_FALSE(summaries.empty());
  CHECK(summaries[0].session_id == sid);
  CHECK(summaries[0].preview.find("First prompt for resume test") != std::string::npos);

  auto resolved = eng1.storage().resolve_session_id(sid.substr(0, 6));
  REQUIRE(resolved.has_value());
  CHECK(*resolved == sid);

  neoagent::core::QueryEngine eng2(tmp, settings, nullptr, std::make_unique<MockProvider>());
  REQUIRE(eng2.resume_session("latest"));
  CHECK(eng2.session_id() == sid);
  CHECK(eng2.messages().size() >= 2);
  CHECK(eng2.goal().state().objective == "Verify resume persistence");

  std::filesystem::remove_all(tmp);
}

TEST_CASE("System prompt loads CLAUDE.md/AGENTS.md and supports override/append", "[prompt]") {
  const auto tmp = std::filesystem::temp_directory_path() / "neoagent_prompt_test";
  std::filesystem::remove_all(tmp);
  std::filesystem::create_directories(tmp);
  {
    std::ofstream(tmp / "CLAUDE.md") << "Follow CLAUDE rules.\n";
    std::ofstream(tmp / "AGENTS.md") << "Follow AGENTS rules.\n";
  }

  neoagent::config::Settings settings;
  neoagent::core::QueryEngine eng(tmp, settings, nullptr, std::make_unique<MockProvider>());
  const std::string def_prompt = eng.build_system_prompt();
  CHECK(def_prompt.find("C++23") == std::string::npos);
  CHECK(def_prompt.find("Follow CLAUDE rules.") != std::string::npos);
  CHECK(def_prompt.find("Follow AGENTS rules.") != std::string::npos);

  settings.system_prompt = "Custom base prompt.";
  settings.append_system_prompt = "Extra appended rule.";
  neoagent::core::QueryEngine eng2(tmp, settings, nullptr, std::make_unique<MockProvider>());
  const std::string custom_prompt = eng2.build_system_prompt();
  CHECK(custom_prompt.find("Custom base prompt.") != std::string::npos);
  CHECK(custom_prompt.find("You are NeoAgent") == std::string::npos);
  CHECK(custom_prompt.find("Follow CLAUDE rules.") != std::string::npos);
  CHECK(custom_prompt.find("Extra appended rule.") != std::string::npos);

  std::filesystem::remove_all(tmp);
}

TEST_CASE("TokenUsage computes Cache Hit percentage accurately", "[usage]") {
  neoagent::core::TokenUsage u;
  CHECK(u.cache_hit_percent() == 0.0);

  u.input_tokens = 1000;
  u.cache_read_tokens = 750;
  u.output_tokens = 200;
  CHECK(u.total() == 1200);
  CHECK(u.cache_hit_percent() == 75.0);
}

TEST_CASE("sanitize_utf8 handles invalid GBK/binary bytes safely for JSON", "[utf8]") {
  std::string broken = "hello \xB4\xED\xCE\xF3 world";
  std::string clean = neoagent::core::sanitize_utf8(broken);
  nlohmann::json j = {{"text", clean}};
  CHECK_NOTHROW(j.dump());
  CHECK(clean.find("hello ") == 0);
  CHECK(clean.find(" world") != std::string::npos);
}
