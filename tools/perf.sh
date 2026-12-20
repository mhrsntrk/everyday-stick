#!/bin/sh
# Usage: tools/perf.sh <app id> [settle_s]  -> CPU per task, loop rate, heap after settling in the app
cd "$(dirname "$0")/.." || exit 1
app=${1:-home}; settle=${2:-3}
printf 'open %s\nsleep %s\nperf 3000\nsleep 3.6\nstat\n' "$app" "$settle" > /tmp/es-perf.txt
tools/py run /tmp/es-perf.txt 2>&1 | grep -aE "^#PERF (window|task)|^app=" | sed 's/^#PERF //; s/ psram=.*//'
