#!/bin/sh
# check.sh: the shader bytecode in the tree was made from the shaders in
# the tree.  Every header compile.sh writes records the hash of its
# source; a shader changed without a rebuild fails here.  Needs nothing
# but sha256sum, so it runs anywhere.
here=$(cd "$(dirname "$0")" && pwd)
src="$here/../../src/hw/shaders"
out="$here/../../src/hw"
fail=0
n=0
for h in "$out"/spirv/*.h "$out"/dxbc/*.h "$out"/dxil/*.h "$out"/d3dbc/*.h "$out"/d3dbc2/*.h "$out"/dksh/*.h "$out"/dksh2/*.h "$out"/air/*.h; do
	[ -f "$h" ] || continue
	file=$(sed -n '1s|^/\* \([^ ]*\) - made by.*|\1|p' "$h")
	want=$(sed -n 's|^ \* source-sha256: ||p' "$h")
	have=$(sha256sum "$src/$file" 2>/dev/null | cut -d' ' -f1)
	n=$((n + 1))
	if [ -z "$file" ] || [ "$want" != "$have" ]; then
		echo "STALE  ${h#$out/}: $file changed since it was built; run tools/hw_shaders/compile.sh"
		fail=1
	fi
done
# every renderer has what it includes
for need in spirv/world_vert.h spirv/world_frag.h spirv/screen_vert.h spirv/mv_frag.h \
            spirv/world_hdr_frag.h spirv/encode_frag.h \
            dxbc/world_vert.h dxbc/world_frag.h dxbc/screen_vert.h dxbc/world_hdr_frag.h dxbc/encode_frag.h \
            dxil/world_vert.h dxil/world_frag.h dxil/screen_vert.h dxil/mv_frag.h \
            dxil/world_hdr_frag.h dxil/encode_frag.h \
            d3dbc/world_vert.h d3dbc/world_frag.h \
            d3dbc2/world_vert.h d3dbc2/world_frag.h d3dbc2/light_vert.h d3dbc2/light4_frag.h \
            spirv/light_vert.h spirv/light_frag.h dxbc/light_vert.h dxbc/light_frag.h \
            dxil/light_vert.h dxil/light_frag.h d3dbc/light_vert.h d3dbc/light4_frag.h \
            dksh/world_vert.h dksh/world_frag.h dksh/light_vert.h dksh/light_frag.h \
            dksh2/world_vert.h dksh2/world_frag.h dksh2/light_vert.h dksh2/light_frag.h \
            air/world_vert.h air/world_frag.h air/world_hdr_frag.h air/light_vert.h air/light_frag.h \
            air/screen_vert.h air/encode_frag.h; do
	[ -f "$out/$need" ] || { echo "MISSING  $need"; fail=1; }
done
# and nothing of the toolchain's intermediate language is in the tree
if find "$out" -name '*.hlsl' | grep -q .; then
	echo "HLSL in the tree: the Direct3D renderers carry bytecode only"
	fail=1
fi
if find "$out" -name '*.metal' | grep -q .; then
	echo "Metal source in the tree: the Metal renderer carries AIR only"
	fail=1
fi
[ $fail = 0 ] && echo "hw_shaders: $n bytecode headers match their sources"
exit $fail
