UNVERIFIED: cbm-ufunction-edges
# C++ UFUNCTION decorators and AS to C++ UFUNCTION binding

## Done (worktree branch, one commit, not pushed)
1. internal/cbm/extract_defs.c: `cpp_ufunction_tail` + `cpp_ufunction_decorator`, hooked into `extract_decorators`
   (C++ only, when no grammar decorator was found). tree-sitter-cpp mis-parses `UFUNCTION(...)` in three shapes
   (call ERROR, field_declaration with parenthesized declarator, bare declaration), sometimes merged with
   `public:`/GENERATED_BODY(); so the macro is matched textually as the TAIL of the nearest named non-comment
   sibling before a function_definition/declaration/field_declaration. Decorator text = `UFUNCTION(...)`, same as AS.
2. src/pipeline/registry.c/pipeline.h: registry `reflected` set (`cbm_registry_mark_reflected`, `_json`,
   `cbm_registry_is_reflected`), filled at pass_definitions.c, pass_parallel.c, pipeline_incremental.c.
   `cbm_registry_name_guess_vetoed`: AS caller -> C/C++ target is NOT vetoed when the target is reflected AND strategy is
   `qualified_suffix`, or `unique_name` with candidate_count <= 1. Everything else keeps the veto.
3. Tests: test_extraction.c `extract_cpp_ufunction_macro_decorators`; test_registry.c `name_guess_as_binds_ufunction_only`.

## Test results (build/c/test-runner, clang, per-source objects)
extraction 593 passed; registry 141 passed; c_lsp 787 passed; lang_contract 47 passed. `pass_lsp_cross` is not a
suite name in this runner ("Unknown test suite"); not run. Logs: .claude/ufunc-t-*.log.

## OPEN / risks
- GAP: the C++ extractor does NOT create defs for method PROTOTYPES (declaration/field_declaration without body), only
  for definitions. UE headers mostly declare UFUNCTIONs as prototypes, so the decorator lands only on inline-bodied
  functions; the out-of-line .cpp definition (separate Method node, QN from the .cpp path) carries no UFUNCTION.
  Real-project effect of (2) is limited until prototypes carrying UFUNCTION emit a Method def (suggested: only those),
  or the .cpp def inherits the mark by Class.Method name.
- unique_name + UFUNCTION lifts the veto without receiver info: an engine method call (PC.GetControlledPawn) could bind
  a project UFUNCTION with the same unique name. Tighten in cbm_registry_name_guess_vetoed (one predicate) if wanted.
- Not verified on a real UE index (index_repository forbidden); the `UMyLib::Fn` callee spelling reaching
  qualified_suffix was only tested at registry level (`UMyLib.Spin`).
- Only UFUNCTION handled; UCLASS/USTRUCT/UPROPERTY macros on the C++ side not extracted.
