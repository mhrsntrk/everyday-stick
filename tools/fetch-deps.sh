#!/bin/bash
# Fetch pinned M5Unified / M5GFX into firmware/components (not committed: M5GFX carries ~150 MB of CJK fonts).
set -e
cd "$(dirname "$0")/../firmware/components"
fetch() { # dir url sha
  [ -f "$1/CMakeLists.txt" ] && return
  rm -rf "$1" && mkdir -p "$1" && cd "$1" && git init -q && git remote add o "$2" && git fetch -q --depth 1 o "$3" && git checkout -q FETCH_HEAD && rm -rf .git examples docs && cd ..
}
fetch M5Unified https://github.com/m5stack/M5Unified.git fb20bf98cf73416bf15e004cd4b2237972900f7d
fetch M5GFX https://github.com/m5stack/M5GFX.git 504242a08f9f0518455596316cd83e92c66aeb10
[ -f M5Unified/idf_component.yml ] && mv M5Unified/idf_component.yml M5Unified/idf_component.yml.upstream || true
echo deps ok
