# AngelScript (.as) to C++ binding: scope and status

AngelScript is parsed with the forked grammar (`internal/cbm/vendored/grammars/angelscript`) and extracted
by the C++ extractors (`cbm.c` remaps `CBM_LANG_ANGELSCRIPT` to `CBM_LANG_CPP` after the grammar is chosen).

## Done

| Capability | Where |
|---|---|
| UE decorators as properties | `ue_decorator` is a sibling that precedes the declaration it decorates (class/struct/enum, method, field). `cpp_decorator_types` (lang_specs.c) makes `extract_decorators` collect it into `decorators`. Downstream for free: node property `decorators`, `decorator_words` tokens (`BlueprintCallable`, `EditAnywhere`, ...) from pass_enrichment, and a DECORATES edge to a synthetic `Decorator` node (`UFUNCTION`, `UPROPERTY`, ...). |
| AS class to C++ base INHERITS | `cbm_c_build_cross_registry` registers AS defs; base resolved through the project registry (commit 02896953). |
| AS implicit-this call into an inherited C++ base method | c_lsp `c_resolve_name` walks bases (f2a72ae5). |
| No bare-name AS to C++ guesses | `cbm_registry_name_guess_vetoed` (02896953). `lsp_*` answers are unaffected. |
| Builtin-container receivers (`TArray.Num`) never bind to a project method | c_lsp strategy `lsp_builtin_receiver` (`cbm_pipeline_lsp_external_receiver` skips the registry chain). |

## Why more is not a small change

1. AS can only call C++ that UE reflection exposes (UFUNCTION/UCLASS/UPROPERTY). The C++ side is parsed as plain C++, where
   `UFUNCTION(BlueprintCallable)` is a macro invocation, not a `ue_decorator`. A filter "only bind AS calls to UFUNCTION
   methods" therefore needs a C++-side extraction of the macro (tree-sitter-cpp: an expression statement / declaration
   fragment before the method) first.
2. The typed path (`lsp_type_dispatch`) already binds `Obj.Method()` when the receiver type is known and the C++ header is
   in the registry. Remaining misses are untyped receivers (`auto`, engine types with no header in the project), which
   the veto leaves unbound on purpose: a wrong edge is worse than none.

## Feasible next steps (not done)

1. C++ side: mark methods/classes preceded by `UFUNCTION(`/`UCLASS(`/`UPROPERTY(` macros with the same `decorators`.
2. Then let the AS to C++ veto relax for targets that carry a `UFUNCTION` decorator and whose name is unique in the
   receiver's class chain; keep the veto for everything else.
3. Static library calls `UMyLib::Fn()` are qualified, so c_lsp can bind them once the class is registered; verify with
   a reindex of a UE project before adding anything.
