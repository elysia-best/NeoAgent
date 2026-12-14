#include "neoagent/tools/tool.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

namespace neoagent::tools {

namespace {

std::filesystem::path resolve_path(const std::filesystem::path& working_dir,
                                   const std::string& raw) {
  std::filesystem::path p(raw);
  if (p.is_absolute()) return p;
  return working_dir / p;
}

bool is_within_dir(const std::filesystem::path& base_dir, const std::filesystem::path& target) {
  std::error_code ec;
  const auto base = std::filesystem::weakly_canonical(base_dir, ec);
  const auto cand = std::filesystem::weakly_canonical(target, ec);
  if (ec || base.empty() || cand.empty()) return false;
  auto bi = base.begin();
  auto ci = cand.begin();
  for (; bi != base.end(); ++bi, ++ci) {
    if (ci == cand.end() || *bi != *ci) return false;
  }
  return true;
}

bool is_write_allowed_by_sandbox(const ToolExecutionContext& ctx,
                                 const std::filesystem::path& target) {
  if (!ctx.settings || !ctx.settings->sandbox_enabled) return true;
  if (is_within_dir(ctx.working_dir, target)) return true;
  if (ctx.permissions && !ctx.permissions->plan_file_path.empty()) {
    std::error_code ec;
    if (std::filesystem::weakly_canonical(target, ec) ==
        std::filesystem::weakly_canonical(ctx.permissions->plan_file_path, ec)) {
      return true;
    }
  }
  return false;
}

bool should_skip_dir(const std::string& name) {
  return name == ".git" || name == "node_modules" || name == "out" || name == "build" ||
         name == ".cache" || name == "third_party";
}

bool glob_match(std::string_view pattern, std::string_view text) {
  size_t px = 0, tx = 0;
  size_t star_p = std::string_view::npos, star_t = 0;
  while (tx < text.size()) {
    if (px < pattern.size() && (pattern[px] == '?' || pattern[px] == text[tx])) {
      ++px;
      ++tx;
    } else if (px < pattern.size() && pattern[px] == '*') {
      star_p = px++;
      star_t = tx;
    } else if (star_p != std::string_view::npos) {
      px = star_p + 1;
      tx = ++star_t;
    } else {
      return false;
    }
  }
  while (px < pattern.size() && pattern[px] == '*') ++px;
  return px == pattern.size();
}

// ---- FileRead ----
class FileReadTool final : public Tool {
 public:
  std::string name() const override { return "FileRead"; }
  std::string description() const override {
    return "Read the contents of a file, optionally specifying start_line and end_line (1-based).";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"path", {{"type", "string"}, {"description", "File path"}}},
              {"start_line", {{"type", "integer"}, {"description", "1-based start line"}}},
              {"end_line", {{"type", "integer"}, {"description", "1-based end line"}}}}},
            {"required", nlohmann::json::array({"path"})}};
  }
  bool is_read_only() const override { return true; }
  std::string extract_target_path(const nlohmann::json& input) const override {
    return input.value("path", "");
  }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token) override {
    const std::string raw = input.value("path", "");
    if (raw.empty()) return {"Missing required 'path'", true, ""};
    const auto p = resolve_path(ctx.working_dir, raw);
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return {"Failed to open file: " + p.string(), true, ""};

    const int start_line = std::max(1, input.value("start_line", 1));
    const int end_line = input.value("end_line", start_line + 499);

    std::ostringstream oss;
    std::string line;
    int lineno = 0;
    int emitted = 0;
    while (std::getline(ifs, line)) {
      ++lineno;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (lineno >= start_line && lineno <= end_line) {
        oss << lineno << ": " << line << "\n";
        ++emitted;
      }
      if (lineno > end_line) break;
    }
    if (emitted == 0) {
      return {"(empty file or line range out of bounds; total lines: " + std::to_string(lineno) +
                  ")",
              false, ""};
    }
    return {oss.str(), false, ""};
  }
};

// ---- FileWrite ----
class FileWriteTool final : public Tool {
 public:
  std::string name() const override { return "FileWrite"; }
  std::string description() const override {
    return "Write or overwrite a file with the specified content, creating parent directories if needed.";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"path", {{"type", "string"}, {"description", "Target file path"}}},
              {"content", {{"type", "string"}, {"description", "Full file content"}}}}},
            {"required", nlohmann::json::array({"path", "content"})}};
  }
  std::string extract_target_path(const nlohmann::json& input) const override {
    return input.value("path", "");
  }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token) override {
    const std::string raw = input.value("path", "");
    const std::string content = input.value("content", "");
    if (raw.empty()) return {"Missing required 'path'", true, ""};
    const auto p = resolve_path(ctx.working_dir, raw);
    if (!is_write_allowed_by_sandbox(ctx, p)) {
      return {"Sandbox policy denied FileWrite outside working directory: " + p.string(), true, ""};
    }

    std::error_code ec;
    if (p.has_parent_path()) {
      std::filesystem::create_directories(p.parent_path(), ec);
    }
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs) return {"Failed to write file: " + p.string(), true, ""};
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!ofs.good()) return {"Write error on file: " + p.string(), true, ""};

    std::string diff = "+++ " + p.string() + " (" + std::to_string(content.size()) + " bytes)";
    return {"Successfully wrote " + std::to_string(content.size()) + " bytes to " + p.string(),
            false, std::move(diff)};
  }
};

// ---- FileEdit ----
class FileEditTool final : public Tool {
 public:
  std::string name() const override { return "FileEdit"; }
  std::string description() const override {
    return "Replace an exact substring (old_string) with new_string in an existing file.";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"path", {{"type", "string"}, {"description", "File path"}}},
              {"old_string", {{"type", "string"}, {"description", "Exact text to replace"}}},
              {"new_string", {{"type", "string"}, {"description", "Replacement text"}}},
              {"replace_all", {{"type", "boolean"}, {"description", "Replace all occurrences"}}}}},
            {"required", nlohmann::json::array({"path", "old_string", "new_string"})}};
  }
  std::string extract_target_path(const nlohmann::json& input) const override {
    return input.value("path", "");
  }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token) override {
    const std::string raw = input.value("path", "");
    const std::string old_s = input.value("old_string", "");
    const std::string new_s = input.value("new_string", "");
    const bool replace_all = input.value("replace_all", false);
    if (raw.empty() || old_s.empty()) {
      return {"Missing required 'path' or 'old_string'", true, ""};
    }

    const auto p = resolve_path(ctx.working_dir, raw);
    if (!is_write_allowed_by_sandbox(ctx, p)) {
      return {"Sandbox policy denied FileEdit outside working directory: " + p.string(), true, ""};
    }
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs) return {"Failed to open file: " + p.string(), true, ""};
    std::ostringstream buf;
    buf << ifs.rdbuf();
    std::string content = buf.str();
    ifs.close();

    size_t count = 0;
    size_t pos = 0;
    while ((pos = content.find(old_s, pos)) != std::string::npos) {
      ++count;
      pos += old_s.size();
    }
    if (count == 0) {
      return {"old_string not found in " + p.string(), true, ""};
    }
    if (count > 1 && !replace_all) {
      return {"old_string matched " + std::to_string(count) +
                  " times; provide more context or set replace_all=true",
              true, ""};
    }

    std::string updated;
    pos = 0;
    size_t last = 0;
    while ((pos = content.find(old_s, last)) != std::string::npos) {
      updated.append(content, last, pos - last);
      updated.append(new_s);
      last = pos + old_s.size();
      if (!replace_all) break;
    }
    updated.append(content, last, std::string::npos);

    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    if (!ofs) return {"Failed to write file: " + p.string(), true, ""};
    ofs.write(updated.data(), static_cast<std::streamsize>(updated.size()));

    std::string diff = "--- " + p.string() + "\n+++ " + p.string() + "\n-" + old_s + "\n+" + new_s;
    return {"Replaced " + std::to_string(replace_all ? count : size_t{1}) + " occurrence(s) in " +
                p.string(),
            false, std::move(diff)};
  }
};

// ---- Glob ----
class GlobTool final : public Tool {
 public:
  std::string name() const override { return "Glob"; }
  std::string description() const override {
    return "Find files matching a glob pattern (e.g. '*.cpp', '*test*') under a directory.";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"pattern", {{"type", "string"}, {"description", "Glob pattern"}}},
              {"path", {{"type", "string"}, {"description", "Base directory (default: cwd)"}}}}},
            {"required", nlohmann::json::array({"pattern"})}};
  }
  bool is_read_only() const override { return true; }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token stop_token) override {
    const std::string pattern = input.value("pattern", "*");
    const std::string sub = input.value("path", "");
    const auto base = sub.empty() ? ctx.working_dir : resolve_path(ctx.working_dir, sub);

    std::vector<std::string> matches;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(
             base, std::filesystem::directory_options::skip_permission_denied, ec);
         it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
      if (stop_token.stop_requested()) break;
      if (it->is_directory(ec) && should_skip_dir(it->path().filename().string())) {
        it.disable_recursion_pending();
        continue;
      }
      if (!it->is_regular_file(ec)) continue;
      const std::string rel = std::filesystem::relative(it->path(), base, ec).generic_string();
      const std::string fname = it->path().filename().string();
      if (glob_match(pattern, rel) || glob_match(pattern, fname)) {
        matches.push_back(rel);
        if (matches.size() >= 200) break;
      }
    }
    std::sort(matches.begin(), matches.end());
    std::ostringstream oss;
    for (const auto& m : matches) oss << m << "\n";
    if (matches.empty()) oss << "(no files matched)";
    return {oss.str(), false, ""};
  }
};

// ---- Grep ----
class GrepTool final : public Tool {
 public:
  std::string name() const override { return "Grep"; }
  std::string description() const override {
    return "Search for a regular expression pattern across files in a directory.";
  }
  nlohmann::json input_schema() const override {
    return {{"type", "object"},
            {"properties",
             {{"pattern", {{"type", "string"}, {"description", "Regex pattern"}}},
              {"path", {{"type", "string"}, {"description", "Directory or file (default: cwd)"}}},
              {"glob", {{"type", "string"}, {"description", "Optional filename glob filter"}}}}},
            {"required", nlohmann::json::array({"pattern"})}};
  }
  bool is_read_only() const override { return true; }

  ToolResult execute(const nlohmann::json& input,
                     ToolExecutionContext& ctx,
                     std::stop_token stop_token) override {
    const std::string pat_str = input.value("pattern", "");
    if (pat_str.empty()) return {"Missing required 'pattern'", true, ""};
    const std::string sub = input.value("path", "");
    const std::string filter = input.value("glob", "");
    const auto base = sub.empty() ? ctx.working_dir : resolve_path(ctx.working_dir, sub);

    std::regex re;
    try {
      re = std::regex(pat_str, std::regex::ECMAScript);
    } catch (const std::regex_error& e) {
      return {std::string("Invalid regex: ") + e.what(), true, ""};
    }

    std::ostringstream oss;
    int hit_count = 0;
    auto search_file = [&](const std::filesystem::path& fpath) {
      std::ifstream ifs(fpath);
      if (!ifs) return;
      std::string line;
      int lineno = 0;
      std::error_code ec;
      const std::string rel = std::filesystem::relative(fpath, ctx.working_dir, ec).generic_string();
      while (std::getline(ifs, line) && hit_count < 200) {
        ++lineno;
        if (std::regex_search(line, re)) {
          oss << (rel.empty() ? fpath.string() : rel) << ":" << lineno << ": " << line << "\n";
          ++hit_count;
        }
      }
    };

    std::error_code ec;
    if (std::filesystem::is_regular_file(base, ec)) {
      search_file(base);
    } else {
      for (auto it = std::filesystem::recursive_directory_iterator(
               base, std::filesystem::directory_options::skip_permission_denied, ec);
           it != std::filesystem::recursive_directory_iterator() && hit_count < 200;
           it.increment(ec)) {
        if (stop_token.stop_requested()) break;
        if (it->is_directory(ec) && should_skip_dir(it->path().filename().string())) {
          it.disable_recursion_pending();
          continue;
        }
        if (!it->is_regular_file(ec)) continue;
        if (!filter.empty() && !glob_match(filter, it->path().filename().string())) continue;
        if (it->file_size(ec) > 2 * 1024 * 1024) continue;  // skip huge/binary files
        search_file(it->path());
      }
    }

    if (hit_count == 0) return {"(no matches)", false, ""};
    return {oss.str(), false, ""};
  }
};

}  // namespace

std::unique_ptr<Tool> make_file_read_tool() { return std::make_unique<FileReadTool>(); }
std::unique_ptr<Tool> make_file_write_tool() { return std::make_unique<FileWriteTool>(); }
std::unique_ptr<Tool> make_file_edit_tool() { return std::make_unique<FileEditTool>(); }
std::unique_ptr<Tool> make_glob_tool() { return std::make_unique<GlobTool>(); }
std::unique_ptr<Tool> make_grep_tool() { return std::make_unique<GrepTool>(); }

}  // namespace neoagent::tools
