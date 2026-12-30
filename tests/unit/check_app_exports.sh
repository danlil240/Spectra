#!/bin/sh
# Checks the dynamic symbols that the spectra executable, or the library it
# shares with the other programs, exports for native plugins: Spectra's own code, ImGui and the spectra_* C functions, and none
# of the third-party libraries compiled into it (they would interpose over
# the versions a plugin's own dependencies load).
# usage: check_app_exports.sh <spectra executable or libspectra_runtime.so>
bin="$1"
if [ ! -f "$bin" ]; then
    echo "no such binary: $bin"
    exit 1
fi
syms=$(nm -D --defined-only "$bin" | awk '{print $3}')
fail=0
for need in spectra_host_build_id _ZN7spectra _ZN5ImGui5BeginEPKcPbi; do
    if ! printf '%s\n' "$syms" | grep -q "$need"; then
        echo "missing export: $need"
        fail=1
    fi
done
# Third-party names.  A symbol that names a Spectra type or function anywhere
# (a third-party template instantiated for Spectra types, kept out of line in
# Debug builds; a function-local static) is Spectra's own: nothing else
# defines it.
bad=$(printf '%s\n' "$syms" | grep -v '7spectra' \
    | grep -E 'ZSTD_|LZ4_|mcap|flatbuffers|tinyxml2|stbi_|glfw|msdf|_ZN7Eigen' | head -20)
if [ -n "$bad" ]; then
    echo "unexpected exports:"
    printf '%s\n' "$bad"
    fail=1
fi
[ $fail -eq 0 ] && echo "exports ok ($(printf '%s\n' "$syms" | wc -l) symbols)"
exit $fail
