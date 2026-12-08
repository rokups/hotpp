#!/usr/bin/env bash
# Build the tree-sitter-hot parser as a shared library for ast-grep.
# Usage: tools/build-ast-grep-lang.sh [output-dir]  (default: editors/tree-sitter-hot/build)
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
grammar="$root/editors/tree-sitter-hot"
out="$(realpath -m "${1:-$grammar/build}")"
mkdir -p "$out"
(cd "$grammar" && tree-sitter generate)
cc -shared -fPIC -O2 -I "$grammar/src" "$grammar/src/parser.c" -o "$out/hot.so"
cat <<SNIPPET
Built $out/hot.so. Put this in sgconfig.yml:

customLanguages:
  hot:
    libraryPath: $out/hot.so
    extensions: [hot]
    expandoChar: _
SNIPPET
