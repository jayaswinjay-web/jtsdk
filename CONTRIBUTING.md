# Contributing to JTS GO

Thanks for wanting to contribute to JTS GO! Whether you're reporting a bug, suggesting a feature, writing docs, or opening a pull request — you're helping make the easiest programming language even better.

---

## Table of Contents

- [Code of Conduct](#code-of-conduct)
- [Getting Started](#getting-started)
- [How to Contribute](#how-to-contribute)
  - [Report a Bug](#report-a-bug)
  - [Suggest a Feature](#suggest-a-feature)
  - [Improve Documentation](#improve-documentation)
  - [Submit Code](#submit-code)
- [Development Setup](#development-setup)
- [Project Structure](#project-structure)
- [Style Guide](#style-guide)
- [Commit Messages](#commit-messages)
- [Need Help?](#need-help)

---

## Code of Conduct

Please read and follow our [Code of Conduct](CODE_OF_CONDUCT.md). Be kind, be respectful, and remember that everyone here was once a beginner too.

---

## Getting Started

1. **Fork** the repository on GitHub.
2. **Clone** your fork:
   ```bash
   git clone https://github.com/your-username/jtsdk.git
   cd jtsdk
   ```
3. **Create a branch** for your work:
   ```bash
   git checkout -b feature/your-feature-name
   ```
4. Make your changes, test them, then open a pull request.

---

## How to Contribute

### Report a Bug

1. Search [open issues](https://github.com/jayaswinjay-web/jtsdk/issues) to check it hasn't been reported.
2. If it's new, [open an issue](https://github.com/jayaswinjay-web/jtsdk/issues/new/choose) using the **Bug report** template.
3. Include:
   - JTS GO version (`jts --version`)
   - OS & platform
   - A minimal code example that reproduces the bug
   - Expected vs. actual output

### Suggest a Feature

1. Open a [feature request issue](https://github.com/jayaswinjay-web/jtsdk/issues/new/choose) using the **Feature request** template.
2. Explain *what* you want, *why* you want it, and (if possible) *how* it could work.
3. Small, focused ideas are more likely to get picked up quickly.

### Improve Documentation

Great docs are just as valuable as great code. You can contribute to:

- `LEARNING_GUIDE.md` — the beginner learning path
- `LANGUAGE_SPEC.md` — the formal language reference
- `README.md` — the project landing page
- `book/` — the HTML documentation and tutorials
- `tutorials/` — runnable `.jts` tutorial files
- `docs/` — other project documentation

### Submit Code

1. Find an issue labeled `good first issue` or `help wanted`, or propose your own change first.
2. Write tests for any new behavior (see `tests/`).
3. Run the existing test suite before submitting.
4. Keep changes small and reviewable. One logical change per PR.

---

## Development Setup

### Toolchain (language core — C)

```bash
# POSIX
sh scripts/build.sh

# Windows
./scripts/build.ps1   # requires MinGW-w64
```

### IDE (C#/WPF)

```bash
cd jtside
.\build.ps1           # auto-provisions .NET SDK to $HOME\.dotnet
```

### npm package

```bash
npm install -g .      # from the repo root
```

---

## Project Structure

```
jtsdk/
├── src/                  # C compiler, core, VM, I/O
│   ├── compiler/         # Tokenizer, parser, AST, bytecode compiler
│   ├── vm/               # Bytecode virtual machine
│   ├── core/             # Core runtime & types
│   └── main.c            # CLI entry point
├── jtside/               # WPF IDE + F# core + native installer
├── vscode-extension/     # VS Code language support & debugger
├── scrolls/              # Standard library packages
├── tutorials/            # 12 beginner tutorials (.jts)
├── book/                 # HTML docs & generated PDFs
├── tests/                # Language test suite
├── examples/             # Example programs
├── scripts/              # Build scripts (POSIX + Windows)
└── bin/                  # Built binaries (win32, linux, darwin)
```

---

## Style Guide

### C (compiler/VM)
- Follow the existing style in `src/` (4-space indent, K&R braces).
- Prefer readable names over clever abbreviations.
- Comment non-obvious logic.

### JTS GO (tutorials/examples)
- Match the style of existing `tutorials/` files.
- Use `say()`, not `print()`.
- Keep examples beginner-friendly.

### Markdown
- Match the tone of the README: clear, friendly, minimal jargon.
- Use the existing badges and formatting conventions.

---

## Commit Messages

Follow [Conventional Commits](https://www.conventionalcommits.org/):

```
<type>(<scope>): <short description>

feat(vm): add bitwise shift-left operator
fix(parser): handle nested try/catch blocks
docs(readme): clarify install steps
test(tokens): cover escaped string literals
```

Types: `feat`, `fix`, `docs`, `test`, `refactor`, `perf`, `chore`, `build`.

---

## Need Help?

- **Discussions**: [GitHub Discussions](https://github.com/jayaswinjay-web/jtsdk/discussions) — ask questions, share ideas.
- **Discord / Community**: join the conversation and say hi.
- **Email**: reach out via the repository owner.

---

<div align="center">

**JTS GO — The easiest programming language to learn.**  
Made with passion by [SETHUPATHI TECHNOLOGIES LLP](https://github.com/jayaswinjay-web).

</div>
