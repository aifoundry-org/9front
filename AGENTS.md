# AGENTS.md — 9front on riscv64 rva23-compliant boards

## Build environment

Build and test the way CI does (`.github/workflows/kernel.yml` and
`smoke.yml`): `.github/ci/build.sh ARCH amd64.tar.gz`, with the
`amd64.tar.gz` seed from the latest release, then `.github/ci/smoke.sh`
and `.github/ci/qemutest.sh`.  `build.sh` writes into the tree it runs
in, so run it in a fresh, disposable checkout.  Do not skip building.

## Coding standard

All C written for 9front **must follow the Plan 9 C style** (`style(6)`,
`/sys/doc/comp.ms`, and the surrounding kernel sources):

- Tabs for indentation, never spaces; `/* */` comments only, no `//`.
- Keep the code readable, understandable and simple on its own; 
  add terse explanatory comments only where needed to help with understanding.
- Do not explain history or attribution of code in comments; rather explain
  the reasoning behind each change, and any other explanation that seems necessary,
  in the git commit message.  
- When comments are needed, keep them in the pre-2026 style: prefer short
  comments which do not need to be complete sentences; otherwise, each
  sentence in a multi-sentence comment must start with a capital letter and use
  proper punctuation.
- Function layout: return type on its own line, name at column 0, opening
  brace on its own line. `if`/`for`/`while` braces on the same line.
- All declarations at the top of the block; no mixed declarations and code,
  no `for(int i...)`.
- Plan 9 types and libs: `u8int`/`u32int`/`uintptr`/`uvlong`, `nil` not
  `NULL`, `nelem()`, `print`/`fprint`/`snprint`, `malloc`/`mallocz`,
  `USED()`, `SET()`. Includes: `<u.h>`, `<libc.h>` (kernel: `u.h`,
  `../port/lib.h`, `mem.h`, `dat.h`, `fns.h`, `io.h`).
- No `const` decoration, no `static inline`, no C99/C11-isms the Plan 9
  compilers (`?c`) don't accept. No `#ifdef` configuration — use `mkfile`s
  and the port/arch split instead.
- Short lowercase identifiers, no camelCase. Kernel errors via
  `error()`/`waserror()`/`poperror()`; user space via `werrstr()`/`sysfatal()`.
- Match the conventions of the file being edited.

## Commit messages

- Try to keep the first line (summary) less than 72 characters
- Word-wrap the rest of the commit message at column 72; try to adjust
  text to avoid breaking lines too early, within reason
- If a patch adjusts something that was wrong earlier, and it's clear
  which patch got it wrong, add Amends <hash>. Reference the hash
  (separately or in prose) when something is being extended or continued.
- Explain reasoning thoroughly but succinctly, including details that
  might have been omitted from code comments
