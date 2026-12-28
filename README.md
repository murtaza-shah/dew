# dew

**Local-first polyglot code intelligence, hash-anchored agent memory, and deterministic PR verification.**

`dew` gives AI coding agents (OpenCode, Claude Code, Cursor) and CI pipelines sub-millisecond codebase orientation, staleness-proof repo memory, and zero-hallucination architectural & diff verification—running 100% locally in a single native binary with **zero cloud uploads and zero LLM API cost**.

---

## Why `dew`?

AI coding agents write code faster than teams can review it—and waste thousands of tokens grepping the same repo every session while forgetting tribal invariants.

`dew` solves both ends of the loop deterministically on your machine or CI runner:

1. **Control the inputs (`dew brief` + `dew remember` + `dew feedback`):**
   - Local F32x4 SIMD Next-Concept Model + ColBERT-style MaxSim chunk reranker + Tree-sitter AST call graph + git co-edit history.
   - Surfaces anchored `file:line (symbol)` entry points, watch companions, passing verify commands, and **SHA-256 hash-anchored repo memories** (automatically marked stale the moment an anchored file changes).
   - Learns online in `<1ms` from every completed episode via `dew feedback`.
2. **Triage PRs by Concept Surprise (`dew surprise`):**
   - A local 512->32->512 Masked Diff Autoencoder trained on your repo's git history ranks changed files by **how surprising they are** relative to the PR goal and historical commit fingerprints—collapsing routine edits and flagging **possibly forgotten companion files**.
3. **Enforce Architecture & Symbol Locks (`dew check` + `dew lock` + `eval_query`):**
   - Declarative `dew.toml` boundaries (`forbid_call`, `forbid_import`, `forbid_reaches`, read-only SQL over `.dew/index.db`), AST symbol locks, and programmable rules written in Pythonic or Maza syntax executed inside a zero-Docker, gas-metered `--pure-only` VM (`dew-vm`).
4. **Prove Tests Aren't Rubber Stamps (`dew mutate` / `dew pbt` / `dew mbt`):**
   - Diff-scoped polyglot mutation testing mutates only changed AST nodes inside an isolated sandbox, catching weak AI-generated tests in seconds.

---

## 60-Second Quickstart

### 1. Install Prebuilt Binaries (macOS Apple Silicon & Linux)

```sh
curl -fsSL https://raw.githubusercontent.com/murtaza-shah/dew/main/install.sh | sh
```

Installs `dew`, `dew-ts` (zero-dependency Tree-sitter sidecar), and `dew-vm` (pure sandboxed VM) into `~/.local/bin` with SHA-256 verification.

### 2. Wire Up Your Coding Agent (1 Command)

```sh
# OpenCode: installs fail-open plugin (Turn-1 briefing, auto-feedback, compaction memory) + MCP server
dew init opencode

# Claude Code: merges dew MCP server into .mcp.json
dew init claude
```

### 3. Try It on Any Git Repository

```sh
# Turn-1 agent orientation (SIMD NCM + MaxSim + AST + memories + episode_id)
dew brief "add rate-limiting middleware to auth routes" --excerpts

# Save a repo invariant anchored to file SHA-256 hashes (auto-stales on edit)
dew remember "Auth token comparison must stay constant-time" --files src/auth.ts --trust verified

# Triage current diff or a commit range by Concept Surprise + forgotten companions
dew surprise --ref main..HEAD --clusters

# Run architecture rules, pure-VM dew.mz checks, and AST symbol locks
dew check

# Run diff-scoped mutation testing on changed code
dew mutate --ref HEAD
```

---

## Deterministic PR Gate (GitHub Action)

Run `dew surprise`, `dew check`, and optional diff-scoped `dew mutate` directly inside your own GitHub Actions runner—**zero source code leaves your infrastructure, zero LLM API keys required**:

```yaml
name: dew PR Gate
on: [pull_request]

permissions:
  contents: read
  pull-requests: write

jobs:
  verify:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4
        with:
          fetch-depth: 0   # enables git-history Concept Surprise & forgotten-companion detection
      - uses: murtaza-shah/dew@v0.0.30
        with:
          include-clusters: 'true'
          # For private commercial repos (public OSS repos are free forever):
          # license-key: ${{ secrets.DEW_LICENSE_KEY }}
          # run-mutate: 'true'
          # mutate-cmd: 'npm test'
```

On every push to a PR, `dew` updates a single summary comment with Concept Surprise rankings, forgotten companion hints, architecture rule status, and optional mutation scores. Private repos can pass `license-key` (or set `DEW_LICENSE_KEY`) for offline license verification—public open-source repos are free forever and never require a key.

---

## Unified MCP Server (15 Tools)

Run `dew mcp` (configured automatically by `dew init opencode` / `dew init claude`) to expose all code intelligence, memory, structural editing, and verification tools over JSON-RPC 2.0 stdio:

| Category | MCP Tools |
| :--- | :--- |
| **Orientation & Memory** | `brief`, `remember`, `recall`, `feedback`, `stats`, `map` |
| **PR & Semantic Diff** | `review_surprise`, `diff`, `hash` |
| **Polyglot AST & Safe Edits** | `query` (callers/callees/impact/unused/dupes/mutations), `slice`, `apply` (syntax-gated, zero writes on parse error) |
| **Rules & Verification** | `check`, `eval_query` (zero-Docker pure Pythonic/Maza VM), `verify` (`pbt`, `mbt`, `mutate`) |

---

## Reproducible Benchmarks (Public OSS Repositories)

`dew` ships two leak-free chronological 80/20 git-history benchmarks (trained strictly on the first 80% of commits, evaluated chronologically on the unseen final 20% with zero future leakage, zero LLM API calls, and zero cloud compute):

**How to read these numbers:**
- **Top-5 / Top-10 Hit Rate & Avg. Rank Quality:** How often the exact file needed for an unseen future commit appears in `dew brief`'s top 5 or top 10 suggestions (`R@5` / `R@10`), and **Avg. Rank Quality** (`MRR`) — higher means the right file lands at #1 or #2 rather than #5.
- **Accidental Edit Caught at #1 / Top-2:** When 1 unrelated file is slipped into a real PR, how often `dew surprise` flags it as the #1 (or Top-2) most suspicious file.
- **Missing File Caught (#1 / Top-5):** When 1 real file is removed from a multi-file PR, how often `dew surprise` predicts that exact missing file at #1 (or within its top 5 suggestions).

```sh
# 1. Turn-1 orientation (`dew brief`: Stage-1 NCM+BM25+CoEdit vs Stage-2 +F32x4 SIMD MaxSim)
maza run --release bench/replay.mz -- /path/to/repo 500

# 2. Concept Surprise (`dew surprise`: Missing-File Prediction + Accidental-Edit Detection)
maza run --release bench/surprise_bench.mz -- /path/to/repo 500
```

### Turn-1 File Orientation (`bench/replay.mz`)

| Repository | Lang | Files | Index + Train | Stage-1 (`NCM+BM25+CoEdit`)<br>Top-5 · Top-10 · Avg. Rank Quality | Stage-2 (`+F32x4 SIMD MaxSim`)<br>Top-5 · Top-10 · Avg. Rank Quality |
| :--- | :--- | ---: | :--- | :--- | :--- |
| **`honojs/hono`** | TypeScript | 549 | `154ms` + `27ms` | Top-5 `66.1%` · Top-10 `76.7%` · Avg. Rank `70.8%` (`1.8ms/q`) | **Top-5 `67.4%`** (+1.3) · Top-10 `76.7%` · Avg. Rank `71.1%` (`7.9ms/q`) |
| **`gin-gonic/gin`** | Go | 136 | `38ms` + `23ms` | Top-5 `71.6%` · Top-10 `81.7%` · Avg. Rank `73.3%` (`0.4ms/q`) | **Top-5 `71.9%`** (+0.3) · Top-10 `81.7%` · Avg. Rank `73.5%` (`11.4ms/q`) |
| **`BurntSushi/ripgrep`** | Rust | 227 | `112ms` + `23ms` | Top-5 `59.1%` · Top-10 `70.7%` · Avg. Rank `51.8%` (`0.8ms/q`) | **Top-5 `61.7%`** (+2.6) · Top-10 `70.4%` · Avg. Rank `52.4%` (`19.9ms/q`) |
| **`pallets/flask`** | Python | 227 | `84ms` + `26ms` | Top-5 `42.0%` · Top-10 `56.3%` · Avg. Rank `51.1%` (`0.8ms/q`) | **Top-5 `42.1%`** (+0.1) · **Top-10 `57.5%`** (+1.2) · Avg. Rank `52.3%` (`14.9ms/q`) |

### Concept Surprise & Forgotten Companions (`bench/surprise_bench.mz`)

| Repository | Lang | Multi-file Commits | Accidental Edit Caught at #1 | Accidental Edit Caught in Top-2 | Accidental vs. Real Surprise Score | Missing File Caught (#1 / Top-5) | Latency |
| :--- | :--- | ---: | ---: | ---: | :--- | :--- | ---: |
| **`honojs/hono`** | TypeScript | 67 | **92.5%** | **95.5%** | `77.5%` vs `28.1%` | **58.2%** / **76.1%** | `60–103us` |
| **`gin-gonic/gin`** | Go | 61 | **91.8%** | **96.7%** | `81.2%` vs `35.8%` | **50.8%** / **57.3%** | `24–50us` |
| **`pallets/flask`** | Python | 62 | **88.7%** | **95.1%** | `79.5%` vs `51.5%` | `14.5%` / **41.9%** | `43–61us` |
| **`BurntSushi/ripgrep`** | Rust | 32 | **71.8%** | **93.7%** | `80.7%` vs `53.5%` | `31.2%` / **37.5%** | `47–57us` |

---

## Architecture Highlights

- **Built in [Maza](https://github.com/murtaza-shah/maza):** Native LLVM binary, atomic reference counting + copy-on-write value semantics, compile-time enforced purity (`src/core/**` is 100% pure with zero filesystem, SQL, or spawn access verified by `maza.toml` rules).
- **Zero-dependency Tree-sitter sidecar (`dew-ts`):** Read-only C sidecar (`sidecar/dew-ts.c`) indexing polyglot ASTs into `.dew/index.db` (SQLite WAL).
- **Separate memory store (`.dew/memory.db`):** Durable memories and episode history survive AST reindexes and auto-migrate legacy `.yaad/yaad.db` stores.
- **Bonus built-in modal TUI:** Running `dew [path]` with no subcommand opens `dew`'s built-in modal terminal editor with AST text objects, impact-ranked `:review`, and live Next-Edit Jump predictions.

---

## Building From Source

Requires the [Maza](https://github.com/murtaza-shah/maza) compiler, a C compiler (`cc`), and `libsqlite3-dev`:

```sh
maza check
maza test
maza build --release -o dew
cc -O2 -Wall -Wextra sidecar/dew-ts.c -ldl -o dew-ts   # omit -ldl on macOS
```

---

## Licensing (Open Source + Commercial Binaries)

- **Source code:** 100% open source under the [MIT License](./LICENSE). Audit it, modify it, or build it from source freely.
- **Official prebuilt binaries & GitHub Action:** Free for personal use, research, and public open-source repositories. Commercial / private-organization use of official prebuilt binaries or official CI distributions requires a commercial license after a 30-day evaluation period (see [COMMERCIAL-LICENSE.md](./COMMERCIAL-LICENSE.md)).
- **Offline Licensing:** Commercial license keys are verified 100% offline with zero network calls or telemetry (`dew license activate <key>` locally, or `DEW_LICENSE_KEY` in CI).
