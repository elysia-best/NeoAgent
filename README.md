# NeoAgent

```text
 /\_/\
( o.o )  NeoAgent
 > ^ <   Cross-platform statically linked C++23 AI Coding Agent
```

**NeoAgent** 是一个跨平台（Windows / Linux）、静态链接的 C++23 终端 AI Coding Agent，参考 Claude Code 的 Agent 架构设计。

---

## 核心特性

- **Agent 引擎**：流式响应、并发只读工具批执行 + 串行变更工具编排、上下文自动压缩、JSONL 会话持久化与 `--resume` 恢复。
- **Goal 模式**：自主多轮续行状态机（轮次/Token 预算上限、连续 3 次阻塞审计、`Goal` 工具与 `/goal` 斜杠命令）。
- **Plan Mode**：只读探索与计划编写模式（锁定写权限仅允许编辑会话计划文件，退出时触发用户/ACP 审批并恢复执行模式）。
- **ACP 协议（Agent Client Protocol）**：`--acp` 模式作为 stdio JSON-RPC 2.0 (`ndjson`) 服务端，支持编辑器/IDE 直接接入及双向权限审批。
- **自定义模型供应商**：内置 Anthropic Messages API 与 OpenAI 兼容协议（`anthropic`、`openai`、`deepseek`、`groq`、`qwen`、`ollama`），支持 `~/.neoagent/providers.json` 自定义端点与兼容矩阵。
- **Web Search & Web Fetch**：内置 Tavily、Brave 及免 API Key 的 Bing 回退搜索，网页抓取自动转 Markdown。
- **跨平台沙箱**：
  - **Linux**：基于 Google `sandboxed-api`（Apache 2.0）改造的 Landlock + Seccomp-BPF + Sanitizer + RLimits 沙箱。
  - **Windows**：纯用户态 Win32 Job Objects（内存/CPU/进程/UI 限制 + 进程树终止）+ Restricted Low-Integrity Token。
- **响应式 TUI**：基于 [ArthurSonzogni/RTXUI](https://github.com/ArthurSonzogni/RTXUI)（HTML + CSS + C++ 状态绑定），支持原生 Markdown 渲染、湖蓝色猫猫主题及 `/` 实时命令与参数补全（`Tab` / `↑` `↓` / `Enter` / `Esc`）。
- **网络层**：全部依赖由 CPM.cmake 管理，使用静态 `libcurl` + `OpenSSL`（Windows 自动启用 `CURLSSLOPT_NATIVE_CA`）。

---

## 配置指南

NeoAgent 采用分层配置合并机制，优先级从低到高如下：

1. 全局供应商表：`~/.neoagent/providers.json`（Windows 为 `%USERPROFILE%\.neoagent\providers.json`）
2. 全局配置：`~/.neoagent/settings.json`
3. 项目配置：`<项目目录>/.neoagent/settings.json`
4. 本地覆盖配置（建议加入 `.gitignore`）：`<项目目录>/.neoagent/settings.local.json`
5. 环境变量
6. CLI 命令行参数（或 `--config <path>`）

> 可通过环境变量 `NEOAGENT_HOME` 自定义 `~/.neoagent` 主目录路径。

### 1. 主配置文件 (`settings.json`)

在 `~/.neoagent/settings.json` 或项目 `.neoagent/settings.json` 中写入：

```json
{
  "provider": "deepseek",
  "model": "deepseek-chat",
  "permissionMode": "default",
  "webSearchAdapter": "auto",
  "maxTurns": 50,
  "maxTokens": 8192,
  "plansDirectory": "",
  "sandbox": {
    "enabled": true,
    "allowNetwork": false
  },
  "permissions": {
    "defaultMode": "default",
    "allow": [
      "FileRead",
      "Glob",
      "Grep"
    ],
    "deny": []
  }
}
```

字段说明：
| 字段 | 说明 | 可选值 / 默认值 |
| --- | --- | --- |
| `provider` | 默认模型供应商 ID | `anthropic`、`openai`、`deepseek`、`groq`、`qwen`、`ollama` 或自定义 ID |
| `model` | 默认模型名（留空则使用当前供应商的 `defaultModel`） | 如 `claude-sonnet-4-20250514`、`deepseek-chat`、`gpt-4o` |
| `permissionMode` | 默认权限模式 | `default` \| `acceptEdits` \| `plan` \| `dontAsk` \| `bypassPermissions` |
| `webSearchAdapter` | Web Search 适配器 | `auto`（优先 Tavily → Brave → Bing）\| `tavily` \| `brave` \| `bing` |
| `sandbox.enabled` | 是否对 `Shell` 工具启用操作系统沙箱 | `true`（默认）\| `false` |
| `sandbox.allowNetwork` | 沙箱内子进程是否允许联网 | `false`（默认）\| `true` |
| `permissions.allow` / `deny` | 工具级白名单 / 黑名单规则（`deny` 优先） | 工具名数组，支持 `*` |

### 2. 自定义模型供应商 (`providers.json`)

在 `~/.neoagent/providers.json` 中配置自定义供应商（会与内置供应商合并，同 `id` 覆盖内置项）：

```json
[
  {
    "id": "my-deepseek",
    "kind": "openai-compat",
    "baseUrl": "https://api.deepseek.com/v1",
    "apiKeyEnv": "DEEPSEEK_API_KEY",
    "defaultModel": "deepseek-chat",
    "compatRule": "deepseek"
  },
  {
    "id": "local-vllm",
    "kind": "openai-compat",
    "baseUrl": "http://127.0.0.1:8000/v1",
    "apiKey": "local-token",
    "defaultModel": "Qwen/Qwen2.5-Coder-32B-Instruct",
    "compatRule": "permissive"
  },
  {
    "id": "my-anthropic-proxy",
    "kind": "anthropic",
    "baseUrl": "https://your-proxy.example.com",
    "apiKeyEnv": "ANTHROPIC_API_KEY",
    "defaultModel": "claude-sonnet-4-20250514"
  }
]
```

`compatRule` 可选值：
- `strict-openai`：标准 OpenAI Chat Completions 协议（默认）
- `deepseek`：透传并回传 `reasoning_content`（适配 DeepSeek R1 / Reasoner）
- `groq`：自动裁剪 `stream_options.include_usage`
- `permissive`：宽松 OpenAI 兼容模式（适配 Ollama / vLLM / 通义千问等）

> 也可以直接将 `"providers": [...]` 数组写在 `settings.json` 中。API Key 推荐通过 `apiKeyEnv` 从环境变量读取，避免明文提交到仓库。

### 3. 常用环境变量

```bash
# 模型供应商 Key（按当前 provider 自动读取）
export ANTHROPIC_API_KEY="sk-ant-..."
export OPENAI_API_KEY="sk-..."
export DEEPSEEK_API_KEY="sk-..."
export GROQ_API_KEY="gsk_..."
export DASHSCOPE_API_KEY="sk-..."

# 可选：覆盖默认端点、供应商与模型
export ANTHROPIC_BASE_URL="https://api.anthropic.com"
export OPENAI_BASE_URL="https://api.openai.com/v1"
export NEOAGENT_PROVIDER="deepseek"
export NEOAGENT_MODEL="deepseek-chat"

# 可选：Web Search 适配器与 Key（未设置时自动回退免 Key 的 Bing 搜索）
export WEB_SEARCH_ADAPTER="auto"   # auto | tavily | brave | bing
export TAVILY_API_KEY="tvly-..."
export BRAVE_API_KEY="BSA..."
```

---

## 使用方式

### 启动交互式 TUI
```bash
./neoagent              # 新建会话
./neoagent -c           # 继续当前目录最近一次会话 (--continue)
./neoagent -r           # 打开交互式历史会话选择器 (--resume)
./neoagent -r <id前缀>  # 按会话 ID 或前缀直接恢复
```

TUI 内置斜杠命令（输入 `/` 即可弹出实时补全菜单，支持 `Tab` 补全、`↑`/`↓` 选择、`Enter` 执行、`Esc` 取消）：
- `/resume` | `/resume latest` | `/resume <id前缀>`（打开交互式会话选择器或直接恢复会话）
- `/goal <目标>` | `/goal status|pause|resume|complete|clear`
- `/plan enter|exit|status`
- `/provider <id>`（输入 `/provider ` 自动补全所有已配置供应商）
- `/model <name>`
- `/mode default|acceptEdits|plan|dontAsk|bypassPermissions`
- `/sandbox on|off|status`
- `/status` · `/clear` · `/help` · `/exit`

### 无头模式 (`--print`) 与系统提示词
```bash
./neoagent --provider deepseek --model deepseek-chat -p "总结当前目录结构"
./neoagent --output-format json -p "列出所有 C++ 源文件"
./neoagent --plan -p "为缓存模块制定实现计划"
./neoagent --goal "修复所有单元测试并确保构建通过" -p "开始执行"
./neoagent --system-prompt "你是一个代码审查专家" -p "审查最近修改"
./neoagent --append-system-prompt "请始终用中文简洁回答"
```

> 启动时会自动读取当前工作目录下的 `CLAUDE.md`、`AGENTS.md` 和 `CLAUDE.local.md` 并注入系统提示词。

### ACP 协议模式 (`--acp`)
供支持 Agent Client Protocol 的编辑器 / IDE 作为子进程拉起：
```bash
./neoagent --acp
```
所有日志自动重定向到 `stderr`，`stdout` 仅输出严格的行分隔 JSON-RPC 2.0 (`ndjson`) 消息。

---

## 从源码构建（静态链接）

前置要求：CMake ≥ 3.24、C++23 编译器（GCC 13+ / Clang 18+ / MSVC 2022）、Ninja、OpenSSL 静态库（若本地未找到，CPM 将自动回退拉取 `openssl-cmake`）。

### Windows (MinGW-w64)
```powershell
cmake --preset windows-mingw-release
cmake --build out/build/windows-mingw-release -j 8
ctest --test-dir out/build/windows-mingw-release --output-on-failure
```

### Windows (MSVC)
```powershell
cmake --preset windows-msvc-release
cmake --build out/build/windows-msvc-release --config Release
```

### Linux / WSL
```bash
cmake --preset linux-gcc-release
cmake --build out/build/linux-gcc-release -j "$(nproc)"
ctest --test-dir out/build/linux-gcc-release --output-on-failure
```

---

## CI/CD

仓库内置 GitHub Actions 工作流（[`.github/workflows/ci.yml`](.github/workflows/ci.yml)），在 `push` / `pull_request` / 手动触发时自动使用 **GCC** 构建并测试双端产物：
- **Linux (`ubuntu-24.04` GCC)**：编译静态链接的 `neoagent`，运行 `ctest` 与 `--acp` 冒烟测试，上传 `neoagent-linux-x86_64-gcc` Artifact。
- **Windows (`windows-latest` MSYS2 UCRT64 GCC)**：使用静态 OpenSSL 编译 `neoagent.exe`，运行 `ctest`、ACP 冒烟测试与 `objdump` 依赖检查，上传 `neoagent-windows-x86_64-gcc` Artifact。
- **自动发布**：推送 `v*` 标签（如 `git tag v0.1.0 && git push origin v0.1.0`）会自动创建 GitHub Release 并附带双端压缩包。

---

## 第三方许可证

- Linux 沙箱部分文件（`src/sandbox/linux/{bpf_helper.h,bpf_helper.c,landlock.hpp,landlock.cpp,sanitizer.hpp,sanitizer.cpp}`）复制并改造自 [google/sandboxed-api](https://github.com/google/sandboxed-api)，遵循 **Apache License 2.0**（详见 [THIRD_PARTY_LICENSES/sandboxed-api-LICENSE](file:///d:/Projects/Hobby/NeoAgent/NeoAgent/THIRD_PARTY_LICENSES/sandboxed-api-LICENSE)）。
- TUI 渲染引擎使用 [ArthurSonzogni/RTXUI](https://github.com/ArthurSonzogni/RTXUI)（MIT License）。
- 网络层使用 [curl](https://github.com/curl/curl) 与 [OpenSSL](https://github.com/openssl/openssl)。
