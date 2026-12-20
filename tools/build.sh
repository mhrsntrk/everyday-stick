#!/bin/bash
# Build firmware; print only diagnostics and the result.
cd "$(dirname "$0")/../firmware" && source ~/esp/esp-idf-v5.5.7/export.sh >/dev/null 2>&1
mkdir -p build
LIST=$(find main -name "*.c" -o -name "*.cpp" | sort | shasum | cut -c1-12)
if [ "$(cat build/.srclist 2>/dev/null)" != "$LIST" ]; then idf.py reconfigure > build/es-build.log 2>&1; echo "$LIST" > build/.srclist; fi
idf.py build > build/es-build.log 2>&1; rc=$?
grep -E "^/.*(error|warning):" build/es-build.log | sed "s#$(pwd)/##" | sort -u | head -${1:-40}
grep -E "undefined reference|region .* overflowed|Error:" build/es-build.log | head -10
if [ $rc -eq 0 ]; then echo "BUILD OK"; grep -E "app partition|bytes free|Binary size" build/es-build.log | tail -2; else echo "BUILD FAILED rc=$rc"; fi
exit $rc
