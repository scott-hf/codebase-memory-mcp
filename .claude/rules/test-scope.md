# Test scope (Scott, 2026-12-06)

Run only the suites relevant to the change, never the full suite, unless Scott asks.

- The ASan test binary compile is the slow part (~1.5 h serial). Reuse `build/c/test-runner.exe` when sources it covers are unchanged; rebuild only after a source change.
- Run directly from Git Bash, in the background, output to a `.claude/*.log` (never via `timeout` or `make test-focused` in a background shell):
  `export PATH=/e/msys64/clang64/bin:/e/msys64/usr/bin:$PATH TEMP='C:\Users\scott\AppData\Local\Temp'; build/c/test-runner <suite>`
- Relevant suites for C-family / AngelScript / LSP work: `c_lsp`, `extraction`, `lang_contract`, `registry` and `parallel` (the lsp_cross cases live there; there is no `pass_lsp_cross` suite) and call-manifest suites.
- Known failures unrelated to our work (do not chase): `test_test_impact_git.c` (2), `test_daemon_ipc.c` (5), `test_mem.c` (1); repro `repro_lsp_go_py` (Go interface dispatch), `repro_lsp_java_cs` (Java overload).
- Build only on `main` in the main checkout `E:\gitprojects\codebase-memory-mcp` (Scott, 2026-12-08): no worktree or side-branch builds, one writer at a time, reuse `build/c` objects. Set `CXX=clang++` (no g++ here).
- Parallel builds are the default: always pass `-j$(nproc)` (8 here) to `make -f Makefile.cbm`; when two builds run at once (e.g. a worktree worker), split the cores (`-j4` each). Agents in a worktree get a cold build, never copy objects across trees.
- Builds follow GS-4.13: workers cap each build/test call at 3 min and hand long ones back; the primary runs them as background jobs.
- Never push to DeusData (upstream); only the fork `scott-hf/codebase-memory-mcp`.
