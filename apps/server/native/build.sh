#!/usr/bin/env bash
# Compiles the optional native code into apps/server/native/build. Needs a C compiler (gcc or clang).
set -euo pipefail
cd "$(dirname "$0")"
case "$(uname -s)" in
  Darwin) ext=dylib ;;
  MINGW* | MSYS* | CYGWIN*) ext=dll ;;
  *) ext=so ;;
esac
compiler=${CC:-$(command -v cc || command -v gcc || command -v clang)}
mkdir -p build
"$compiler" -O3 -shared -fPIC -fvisibility=hidden -Wall -Wno-unused-parameter -o "build/vectors.$ext" vectors.c
