#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 1 ]; then
    echo "Usage: $0 <path-to-libcrux.{so,dylib}>" >&2
    exit 2
fi

LIB="$1"
if [ ! -f "$LIB" ]; then
    echo "Shared library not found: $LIB" >&2
    exit 1
fi

case "$(uname -s)" in
    Linux)
        exported=$(nm -D --defined-only "$LIB" | awk '$2 ~ /^[TWDBRVu]$/ { print $3 }')
        leaked=$(printf '%s\n' "$exported" | awk 'NF && $1 !~ /^crux_/ { print }')
        expected="crux_app_create"
        ;;
    Darwin)
        exported=$(nm -gU "$LIB" | awk '$2 ~ /^[TDBRS]$/ { print $3 }')
        leaked=$(printf '%s\n' "$exported" | awk 'NF && $1 !~ /^_crux_/ { print }')
        expected="_crux_app_create"
        ;;
    *)
        echo "Unsupported OS for ABI symbol check: $(uname -s)" >&2
        exit 1
        ;;
esac

if ! printf '%s\n' "$exported" | grep -qx "$expected"; then
    echo "Missing expected exported symbol '$expected' in $LIB" >&2
    exit 1
fi

if [ -n "$leaked" ]; then
    echo "Unexpected exported symbols in $LIB:" >&2
    printf '%s\n' "$leaked" >&2
    exit 1
fi

count=$(printf '%s\n' "$exported" | awk 'NF { c++ } END { print c + 0 }')
echo "ABI symbol check passed: $count clean crux_* symbols in $LIB"
