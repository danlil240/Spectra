#!/usr/bin/env bash
# Regenerate rust/src/generated/ from the schemas: spectra_ipc_generated.rs
# from the IPC schema, doc_state_generated.rs from the document state schema
# (the node state tables REQ_SET_PROPERTIES carries).
#
# Uses the flatc that CMake builds (build/_deps/flatbuffers-build/flatc,
# v25.2.10, matching the `flatbuffers` crate version) unless FLATC is set.
# CI runs this with --check to fail when a checked-in file is stale.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/.." && pwd)"
flatc="${FLATC:-$root/build/_deps/flatbuffers-build/flatc}"
schemas=("$root/src/ipc/schemas/spectra_ipc.fbs" "$root/src/doc/schema/doc_state.fbs")
outs=(spectra_ipc_generated.rs doc_state_generated.rs)

if [[ ! -x "$flatc" ]]; then
    echo "flatc not found at $flatc (configure the C++ build first, or set FLATC)" >&2
    exit 1
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
for schema in "${schemas[@]}"; do
    "$flatc" --rust -o "$tmp" "$schema"
done

stale=0
for f in "${outs[@]}"; do
    out="$here/src/generated/$f"
    if [[ "${1:-}" == "--check" ]]; then
        if ! diff -u "$out" "$tmp/$f"; then
            stale=1
        fi
    else
        cp "$tmp/$f" "$out"
        echo "wrote $out"
    fi
done
if [[ "${1:-}" == "--check" ]]; then
    if [[ $stale -ne 0 ]]; then
        echo "rust/src/generated is stale: run rust/generate_flatbuffers.sh" >&2
        exit 1
    fi
    echo "generated Rust FlatBuffers code is up to date"
fi
