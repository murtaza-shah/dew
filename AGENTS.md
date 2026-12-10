# Taza Project — Agent Guide

This project is written in **Taza** (compiled natively via LLVM, ARC + copy-on-write value semantics) and maintains its AST, types, call graph, stdlib, and runnable language guide in `.taza/taza.db`.

## Taza Syntax & Idioms Quick Reference

- **Purity (`!`, `=>`, `dbg`)**: Functions without `!` are **pure** (local `var` mutation is allowed, external I/O/`sql`/`spawn`/shared state are rejected). Effectful functions end in `!` (`fn main!() -> i64`, `Io.println!`, `Fs.read_file!`, `Db.open!`, `Http.send!`, `task_join!`, `cell_*!`, `chan_*!`). Pure function types use `->` (`fn(A) -> B`), impure function types use `=>` (`fn(A) => B`); pure functions coerce into impure slots, but impure callbacks cannot be passed to pure HOFs like `Array.map`. Local closures capturing an outer `var` are automatically treated as impure (`=>`). Use `dbg expr` as a debug escape hatch inside pure functions.
- **Top-level only**: declarations (`import`, `const`, `struct`, `enum`, `table`, `machine`, `fn`, `name = |x| expr`, `pub ...`) live at top level; no top-level statements. Semicolons are not used.
- **Namespaced imports**: `import std.Http` binds PascalCase module `Http` (`Http.serve(...)`, `Http.Request`). Supports aliases (`import std.Http as H`) and selective imports (`import std.Http.{Request, Response}`). Only `pub` declarations are exported across files.
- **Pipelines (`|>`)**: `x |> f(a)` passes `x` as first arg `f(x, a)`; supports multi-line leading `|>` and `?` (`raw |> Str.trim |> Conv.parse_i64?`). Stdlib functions are data-first.
- **Bindings & types**: `let x = 1` (immutable), `var n = 0` (mutable, `n += 1`), top-level `const ESC = "\x1b["`. Primitives: `i64`, `f64`, `bool`, `str`, `void`; built-in generics `Option<T>` (`Some(T)`/`None`), `Result<T, E>` (`Ok(T)`/`Err(E)`), `Map<K, V>`, and `Set<T>`.
- **Strings, arrays, maps & sets**: string interpolation `"hi ${name} #${n}"` supports any value (escape literal with `\$`), plus escapes `\n`, `\r`, `\t`, `\0`, `\e`, `\xHH`, `\u{H...}`. Arrays are `[T]` (`let xs = [1, 2]`, empty `[]` inferred from context or annotated `var ys: [str] = []`, append with `ys = push(ys, v)`, COW index update with `Array.set(xs, i, v)` or `ys[i] = v` on `var` bindings, `len(ys)`, `ys[0]`). Generic persistent COW hash containers: `Map<K, V>` (`std.Map`: `Map.new`, `Map.set`, `Map.get` -> `Option<V>`, `Map.get_or`, `Map.remove`, `Map.keys`, `Map.values`, `Map.entries`, `Map.merge`, `Map.filter`, `Map.map_values`) and `Set<T>` (`std.Set`: `Set.new`, `Set.add`, `Set.has`, `Set.remove`, `Set.from_array`, `Set.union`, `Set.intersect`, `Set.diff`, `Set.is_subset`). Both support `len(...)`, structural `==`/`!=`, and `inspect(...)`.
- **Control flow & loops**: `if` and `match` are expressions (`let s = if ok { "yes" } else { "no" }`). Match arms can hold expressions, blocks, or bare `return`/`break`/`continue`. Loops: `for i in 10 { ... }` (0..9), `for x in xs { ... }` (arrays or `Set<T>`), `while cond { ... }`, `break`, `continue`.
- **Structs**: construct with `Http.Response { status: 200, content_type: "text/plain", body: "ok" }`; read fields with `req.body`; mutate fields on `var` bindings (`u.age += 1`, COW). Generic structs/enums supported: `struct Pair<A, B> { ... }`, `enum Either<L, R> { ... }`.
- **Enums, `match`, and `?`**: match arms use `=>` with trailing commas and are checked for exhaustiveness. All fallible stdlib APIs return `Result<T, str>` (or `Option<T>` for absence), so `expr?` chains seamlessly across `std.Http`, `std.Json`, `std.Os`, `std.Fs`, `std.Io`, `std.Conv`, `std.Time`, `std.Db`, `std.Regex`, and `std.Cli`:
```taza
match Json.parse(req.body) {
    Result.Ok(doc) => {
        let name = Json.str_or(doc, "name", "anon")
        return Http.text(200, "hi ${name}")
    },
    Result.Err(e) => return Http.text(400, e),
}
```
  Use `expr?` to propagate `Err(e)` / `None` (`Result<T, E>?` works across functions returning `Result<U, E>` with the same `E`; `Option<T>?` works across `Option<U>`).
- **Scoped cleanup (`defer`)**: `defer stmt` or `defer { ... }` runs in LIFO order on scope exit, `return`, `?`, `break`, or `continue` (e.g. `let tmp = Fs.temp_dir("app-")?; defer Fs.remove_all(tmp)`).
- **Functions, closures & generics**:
  - Named functions are first-class values: `Http.serve(8080, handle_req)`, `xs |> Array.map(Str.upper)`.
  - Short closures (`|x| x * 2`, `|| 42`, `|x| { ... }`) get bidirectional contextual type inference from call sites, bindings, returns, and struct fields; `fn(req: Http.Request) -> Http.Response { ... }` is also supported.
  - Roc-style top-level functions (`double = |x| x * 2`, `pub id = |x| x`) are supported alongside `fn name(...)`.
  - Local closures can capture both `let` (by value) and `var` (shared mutable box); `spawn` closures require `Cell<T>` + `Sync.Mutex` for shared mutable state across threads.
  - Generic functions, structs, and enums: `fn first_or<T>(xs: [T], fallback: T) -> T { ... }`; explicit call type arguments `f<MyType>(...)` are supported.
- **Typed JSON, `machine` snapshots & `comptime` reflection**:
  - `to_json(val) -> str` and `from_json<T>(raw: str) -> Result<T, str>` serialize/deserialize primitives, structs, enums, `Option<T>`, arrays, tuples, `Map<str, V>`, and `Set<T>` with compile-time serializability checks.
  - Every `machine` / `machine!` auto-generates version-fingerprinted `M.save(m) -> str` and `M.load(raw: str) -> Result<M, str>` snapshots.
  - Compile-time type reflection: `comptime for f in fields_of(T) { ... }` (`f.name`, `f.type_name`, `f.index`, `f.type`, `val.(f.name)`), `comptime for v in variants_of(E) { ... }` (`v.name`, `v.tag`, `v.has_payload`), `comptime if ...`, `type_name(T)`, `field_count(T)`, `variant_count(E)`, and `is_struct`/`is_enum`/`is_i64`/`is_f64`/`is_bool`/`is_str`/`is_array`/`is_option`/`is_map`/`is_set`/`is_tuple`/`is_primitive`.
- **Deterministic replay & architecture rules**: `std.Replay` provides SQLite-backed record/replay (`Replay.open!`, `Replay.open_with!`, `Replay.open_env!`, `Replay.call!`, `Replay.stats!`, `Replay.prune!`, `Replay.scrub_json`) with bounded LRU/TTL retention and secret scrubbing. `taza.toml` supports `[[rule]]` architecture checks (Tier 1: `files`/`except`/`forbid_impure`/`forbid_sql`/`forbid_spawn`/`forbid_call`/`forbid_import`; Tier 2: read-only `sql = """..."""` over the AST/graph DB), enforced by `taza check`, `taza build`, and `taza lsp`.
- **Interactive CLI, TUI, regex, filesystem, OS & time**: `std.Term` (`Term.default_options`, `Term.with_session!`, `Term.enter!`, `Term.leave!`, `Term.size!`, `Term.poll_event!`, `Term.wake!`, `Term.parse_input`, `Term.style`, `Term.fg`/`bg`/`bold`/`styled`, `Term.frame`, `Term.put`/`fill`/`set_cell`/`cursor`, `Term.diff`/`render`/`present!`); `std.Cli` (`Cli.app`, `Cli.flag`, `Cli.option`, `Cli.option_int`, `Cli.option_float`, `Cli.option_required`, `Cli.multi_option`, `Cli.parse`, `Cli.parse_os!`, `Cli.usage`); `std.Regex` (`Regex.compile`, `Regex.compile_icase`, `Regex.compile_multiline`, `Regex.is_match`, `Regex.find`, `Regex.find_all`, `Regex.captures`, `Regex.replace`, `Regex.replace_all`, `Regex.split`, `Regex.escape`); `std.Io` (`Io.print!`, `Io.eprint!`, `Io.flush!`, `Io.is_tty!`, `Io.read_line!`, `Io.prompt!`); `std.Fs` (`Fs.exists!`, `Fs.is_file!`, `Fs.is_dir!`, `Fs.read_file!`, `Fs.write_file!`, `Fs.read_dir!`, `Fs.size!`, `Fs.mkdir!`, `Fs.mkdir_all!`, `Fs.remove!`, `Fs.remove_all!`, `Fs.copy!`, `Fs.rename!`, `Fs.chmod!`, `Fs.temp_dir!`); `std.Os` (`Os.args!`, `Os.env!`, `Os.exec!`, `Os.os`, `Os.arch`, `Os.which!`, `Os.home_dir!`); `std.Time` (`Time.now_ms!`, `Time.parse_iso`, `Time.format_iso`, `Time.format_date`, `Time.to_datetime`, `Time.from_datetime`, `Time.add_days`).

## Finding Examples, the Standard Library & Built-ins

Full compiler-verified examples (`v_guide`), the entire standard library (`v_stdlib` under canonical paths `std/{module}` with `origin = 'stdlib'`), and language built-ins (`v_builtins`) are pre-loaded in `.taza/taza.db`. **Do not edit stdlib/guide/builtin rows** — they are enforced read-only by SQLite triggers and `taza apply`.

```sh
# Runnable syntax & cookbook examples (CLI or SQLite)
taza guide                                   # list topics (basics, structs-enums-match, result-errors, closures-generics, http-json, db-sql, concurrency, collections-regex-cli, purity-and-effects, value-semantics-cow, sse-datastar, fs-os-defer, modules-and-migrations, testing, state-machines, comptime-and-json, replay-and-rules, static-site)
taza guide http-json                         # print a complete, compiler-verified example
sqlite3 .taza/taza.db "SELECT topic, summary FROM v_guide;"

# List all stdlib modules (import with e.g. 'import std.http')
sqlite3 .taza/taza.db "SELECT path, module_name FROM modules WHERE origin = 'stdlib' ORDER BY path;"

# Inspect a stdlib module's API (import statement, signature, doc)
sqlite3 -header -column .taza/taza.db "SELECT import_stmt, kind, name, signature, doc FROM v_stdlib WHERE path = 'std/http' ORDER BY kind, name;"

# Read the actual formatted Taza source of any stdlib declaration
sqlite3 .taza/taza.db "SELECT source FROM v_stdlib WHERE name = 'db_transaction';"

# Search across the entire stdlib by keyword
sqlite3 -header -column .taza/taza.db "SELECT import_stmt, kind, signature, doc FROM v_stdlib WHERE name LIKE '%json%' OR doc LIKE '%json%' ORDER BY module_name, name;"

# List language built-ins (print_*, len, push, spawn, Task/Cell/Chan, table, sql, ?)
sqlite3 -header -column .taza/taza.db "SELECT kind, name, signature, doc FROM v_builtins;"
```

## Building, Testing & Editing Project Code

```sh
taza check                  # typecheck project
taza build                  # compile native binary (defaults to [build].out or taza.toml name)
taza run [-- args...]       # compile and run, forwarding program args (e.g. taza run --selftest)
taza test [--filter pat]    # discover & run fn test_*() functions and test files
taza fmt                    # canonical formatter
taza sync                   # sync .taza files + refresh embedded stdlib/guide in .taza/taza.db

# Structural edits with provenance (refuses origin='stdlib')
taza apply replace <qname> 'fn ...'
taza apply add <module-path> 'fn ...'
taza apply rename <old-qname> <new-name>
taza apply delete <qname>

# Query project call graph and variable lifecycle
sqlite3 .taza/taza.db "SELECT caller, callee FROM v_callees;"
sqlite3 .taza/taza.db "SELECT name, event_kind, version, line FROM v_var_lifecycle;"
```
