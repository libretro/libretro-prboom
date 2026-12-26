#!/bin/sh
# compile.sh: the hardware renderers' shader bytecode, from one source.
#
# The shaders under src/hw/shaders are written once, in Vulkan's GLSL, and
# every renderer that takes bytecode carries what this makes of them:
#
#   SPIR-V  src/hw/spirv/*.h   Vulkan       glslangValidator
#   DXBC    src/hw/dxbc/*.h    Direct3D 11  vkd3d-compiler (1.10 or later), or fxc
#   DXIL    src/hw/dxil/*.h    Direct3D 12  dxc
#   D3DBC   src/hw/d3dbc/*.h   Direct3D 9   vkd3d-compiler, or fxc (shader model 3)
#           src/hw/d3dbc2/*.h               fxc (shader model 2)
#   DKSH    src/hw/dksh/*.h    deko3d       uam (https://github.com/devkitPro/uam)
#           src/hw/dksh2/*.h   the Switch 2's, uam2 (ouncebrew's)
#   AIR     src/hw/air/*.h     Metal        gen_air.py here, with spirv-opt and
#                                           the opt of LLVM 3.5 (see gen_air.py)
#
# fxc, dxc and vkd3d-compiler are handed HLSL, which spirv-cross writes
# from the SPIR-V into a temporary directory that is deleted on exit: no
# HLSL is written into the tree and none ships, and the core links
# nothing of this toolchain.  Metal's AIR is made from the SPIR-V
# directly: there is no Metal source at all.  Run it after changing a shader and commit
# the headers; check.sh fails a tree whose headers are older than their
# sources.
#
#   ./compile.sh         from tools/hw_shaders
#   VKD3D=<path> DXC=<path> FXC=<command> UAM=<path> UAM2=<path> OPT=<path> ./compile.sh
#   ONLY=d3dbc ./compile.sh    Direct3D 9's alone, both models, which wants
#                              no more than glslang, spirv-cross, vkd3d and fxc
#
# FXC is fxc of the Windows SDK or, elsewhere, a script that starts it under
# Wine.  Shader model 2 has 64 instructions to a pixel, of which light.frag
# takes 61 there, and vkd3d-compiler has no discard for it.
set -e
here=$(cd "$(dirname "$0")" && pwd)
src="$here/../../src/hw/shaders"
out="$here/../../src/hw"
VKD3D=${VKD3D:-vkd3d-compiler}
DXC=${DXC:-dxc}
FXC=${FXC:-fxc}
UAM=${UAM:-uam}
UAM2=${UAM2:-uam2}

have() { command -v "$1" > /dev/null 2>&1; }
have glslangValidator || { echo "glslangValidator not found (glslang-tools)" >&2; exit 1; }
have spirv-cross     || { echo "spirv-cross not found" >&2; exit 1; }
have "$VKD3D" && "$VKD3D" --print-source-types 2>/dev/null | grep -q '^ *hlsl ' \
	|| { echo "an HLSL-capable vkd3d-compiler not found (set VKD3D=)" >&2; exit 1; }
have "$FXC" || { echo "fxc not found (set FXC=)" >&2; exit 1; }
have python3 || { echo "python3 not found" >&2; exit 1; }
if [ "$ONLY" != d3dbc ]; then
have "$DXC" || { echo "dxc not found (set DXC=)" >&2; exit 1; }
have "$UAM" || { echo "uam not found (set UAM=)" >&2; exit 1; }
have "$UAM2" || { echo "uam2 not found (set UAM2=)" >&2; exit 1; }
have spirv-opt || { echo "spirv-opt not found (spirv-tools)" >&2; exit 1; }
[ -n "$OPT" ] && have "$OPT" || { echo "the opt of LLVM 3.5 not found (set OPT=, see gen_air.py)" >&2; exit 1; }
export OPT
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# name  source  stage  profile  define
variants="
world_vert world.vert vert vs
world_frag world.frag frag ps
screen_vert screen.vert vert vs
mv_frag mv.frag frag ps
world_hdr_frag world.frag frag ps -DHDR
encode_frag encode.frag frag ps
light_vert light.vert vert vs
light_frag light.frag frag ps
light4_frag light.frag frag ps -DUNROLL
"
# shader model 2: a vertex's bytes are read as D3DCOLOR, and the four
# lights side by side
variants2="
world_vert world.vert vert vs -DBGRA
world_frag world.frag frag ps
light_vert light.vert vert vs -DBGRA
light4_frag light.frag frag ps -DCOLUMNS
"

emit() {
	# emit <file> <symbol> <out.h> <source> <built by>
	{
		echo "/* $4 - made by tools/hw_shaders/compile.sh, do not edit"
		echo " * built by: $5"
		echo " * source-sha256: $(sha256sum "$src/$4" | cut -d' ' -f1)"
		echo " */"
		echo "static const unsigned char $2[] = {"
		od -An -tx1 -v -w16 "$1" | sed 's/ \([0-9a-f][0-9a-f]\)/ 0x\1,/g'
		echo "};"
	} > "$3"
}

# strip <file>: a shader without its comments, where fxc has its names
strip() {
	python3 - "$1" <<-'EOF'
		import struct, sys
		b = open(sys.argv[1], "rb").read()
		w = struct.unpack("<%dI" % (len(b) // 4), b)
		o, i = [], 0
		while i < len(w):
		    if w[i] & 0xffff == 0xfffe:
		        i += w[i] >> 16 & 0x7fff
		    else:
		        o.append(w[i])
		    i += 1
		open(sys.argv[1], "wb").write(struct.pack("<%dI" % len(o), *o))
	EOF
}

mkdir -p "$out/spirv" "$out/dxbc" "$out/dxil" "$out/d3dbc" "$out/d3dbc2" "$out/dksh" "$out/dksh2" "$out/air"
glslang_by=$(glslangValidator --version | head -n 1)
vkd3d_by=$("$VKD3D" --version | head -n 1)
fxc_by=$("$FXC" -help 2>/dev/null | tr -d '\r' | sed -n 's/^Microsoft.*Compiler \([0-9.]*\).*/fxc \1/p')
if [ "$ONLY" != d3dbc ]; then
dxc_by=$("$DXC" --version 2>/dev/null | head -n 1)
uam_by=$("$UAM" --version | head -n 1 | sed "s| - Built on.*||")
uam2_by=$("$UAM2" --version | head -n 1 | sed "s| Built on.*||")
fi

echo "$variants" | while read -r name file stage profile define; do
	[ -z "$name" ] && continue
	if [ "$ONLY" != d3dbc ]; then
	glslangValidator -V --target-env vulkan1.0 $define -S "$stage" -o "$tmp/$name.spv" "$src/$file" > "$tmp/log" 2>&1 \
		|| { echo "$name: GLSL to SPIR-V failed"; cat "$tmp/log"; exit 1; }
	if have spirv-val; then
		spirv-val --target-env vulkan1.0 "$tmp/$name.spv" || { echo "$name: SPIR-V does not validate"; exit 1; }
	fi
	[ "$name" = light4_frag ] || emit "$tmp/$name.spv" "spirv_$name" "$out/spirv/$name.h" "$file" "$glslang_by"
	fi

	# Direct3D takes the second texture beside the first
	glslangValidator -V --target-env vulkan1.0 -DMAP_BINDING=1 $define -S "$stage" -o "$tmp/$name.d3d.spv" "$src/$file" > "$tmp/log" 2>&1 \
		|| { echo "$name: GLSL to SPIR-V failed"; cat "$tmp/log"; exit 1; }
	[ "$ONLY" = d3dbc ] || [ "$name" = light4_frag ] || for sm in 50 60; do
		spirv-cross --hlsl --shader-model $sm --output "$tmp/$name.sm$sm.hlsl" "$tmp/$name.d3d.spv" > "$tmp/log" 2>&1 \
			|| { echo "$name: SPIR-V to HLSL (SM $sm) failed"; cat "$tmp/log"; exit 1; }
	done

	if [ "$ONLY" != d3dbc ] && [ "$name" != light4_frag ]; then
	"$VKD3D" -x hlsl -b dxbc-tpf -p "${profile}_5_0" -e main -o "$tmp/$name.dxbc" "$tmp/$name.sm50.hlsl" > "$tmp/log" 2>&1 \
		|| { echo "$name: HLSL to DXBC failed"; cat "$tmp/log"; exit 1; }
	emit "$tmp/$name.dxbc" "dxbc_$name" "$out/dxbc/$name.h" "$file" "$vkd3d_by"

	"$DXC" -nologo -T "${profile}_6_0" -E main -O3 -Fo "$tmp/$name.dxil" "$tmp/$name.sm60.hlsl" > "$tmp/log" 2>&1 \
		|| { echo "$name: HLSL to DXIL failed"; cat "$tmp/log"; exit 1; }
	emit "$tmp/$name.dxil" "dxil_$name" "$out/dxil/$name.h" "$file" "$dxc_by"
	fi

	# Direct3D 9 draws only the world and the light pair, and no HDR; its
	# lights are the unrolled ones, which nothing else takes
	case $name in
		world_hdr_*) ;;
		world_*|light_vert|light4_*)
			spirv-cross --hlsl --shader-model 30 --output "$tmp/$name.sm30.hlsl" "$tmp/$name.d3d.spv" > "$tmp/log" 2>&1 \
				|| { echo "$name: SPIR-V to HLSL (SM 3.0) failed"; cat "$tmp/log"; exit 1; }
			"$VKD3D" -x hlsl -b d3dbc -p "${profile}_3_0" -e main -o "$tmp/$name.d3dbc" "$tmp/$name.sm30.hlsl" > "$tmp/log" 2>&1 \
				|| { echo "$name: HLSL to D3DBC failed"; cat "$tmp/log"; exit 1; }
			emit "$tmp/$name.d3dbc" "d3dbc_$name" "$out/d3dbc/$name.h" "$file" "$vkd3d_by"
			"$VKD3D" -x d3dbc -b d3d-asm -o "$tmp/$name.asm" "$tmp/$name.d3dbc" > /dev/null 2>&1 || true
			[ -n "$KEEP" ] && cp "$tmp/$name.asm" "$tmp/$name.sm30.hlsl" "$KEEP/" 2>/dev/null || true
			;;
	esac

	[ "$ONLY" = d3dbc ] && continue

	# deko3d draws the world and the lights, and has no HDR and no
	# upscaler.  uam's GLSL has no descriptor sets: the uniforms and the
	# textures are numbered apart, the second texture beside the first
	case $name in
		world_vert|world_frag|light_vert|light_frag)
			sed -e '1a #define MAP_BINDING 1' -e 's/layout(set = [0-9]*, /layout(/' "$src/$file" > "$tmp/$name.glsl"
			for sw in 1 2; do
				if [ $sw = 1 ]; then cc=$UAM; by=$uam_by; dir=dksh; else cc=$UAM2; by=$uam2_by; dir=dksh2; fi
				"$cc" -s "$stage" -o "$tmp/$name.dksh" "$tmp/$name.glsl" > "$tmp/log" 2>&1 \
					|| { echo "$name: GLSL to DKSH failed"; cat "$tmp/log"; exit 1; }
				emit "$tmp/$name.dksh" "dksh_$name" "$out/$dir/$name.h" "$file" "$by"
			done
			;;
	esac
	# Metal draws the world and the lights, and encodes HDR10; it has
	# no upscaler.  The second texture is beside the first, as for
	# Direct3D, and the SPIR-V is made one function for gen_air.py
	case $name in
		mv_frag|light4_frag) ;;
		*)
			spirv-opt --inline-entry-points-exhaustive --eliminate-dead-functions \
				"$tmp/$name.d3d.spv" -o "$tmp/$name.air.spv" > "$tmp/log" 2>&1 \
				|| { echo "$name: SPIR-V could not be made one function"; cat "$tmp/log"; exit 1; }
			python3 "$here/gen_air.py" "$name" "$src/$file" "$tmp/$name.air.spv" "$out/air/$name.h" \
				|| { echo "$name: SPIR-V to AIR failed"; exit 1; }
			;;
	esac
	[ -n "$KEEP" ] && cp "$tmp/$name.sm50.hlsl" "$KEEP/" 2>/dev/null || true
	echo "$name: $(stat -c %s "$tmp/$name.spv") bytes SPIR-V"
done

echo "$variants2" | while read -r name file stage profile define; do
	[ -z "$name" ] && continue
	glslangValidator -V --target-env vulkan1.0 -DMAP_BINDING=1 $define -S "$stage" -o "$tmp/$name.sm2.spv" "$src/$file" > "$tmp/log" 2>&1 \
		|| { echo "$name: GLSL to SPIR-V failed"; cat "$tmp/log"; exit 1; }
	# spirv-cross goes no lower than 3.0, and what it writes here is no more
	# than 2.0 takes
	spirv-cross --hlsl --shader-model 30 --output "$tmp/$name.sm2.hlsl" "$tmp/$name.sm2.spv" > "$tmp/log" 2>&1 \
		|| { echo "$name: SPIR-V to HLSL (SM 2.0) failed"; cat "$tmp/log"; exit 1; }
	(cd "$tmp" && "$FXC" -nologo -T "${profile}_2_0" -E main -O3 -Fo "$name.sm2" -Fc "$name.sm2.asm" "$name.sm2.hlsl") > "$tmp/log" 2>&1 \
		|| { echo "$name: HLSL to D3DBC (SM 2.0) failed"; cat "$tmp/log"; exit 1; }
	strip "$tmp/$name.sm2"
	emit "$tmp/$name.sm2" "d3dbc2_$name" "$out/d3dbc2/$name.h" "$file" "$fxc_by"
	[ -n "$KEEP" ] && cp "$tmp/$name.sm2.asm" "$tmp/$name.sm2.hlsl" "$KEEP/" || true
	echo "$name:$(tr -d '\r' < "$tmp/$name.sm2.asm" | sed -n 's|^// approximately \(.*\) used|\1|p' | sed 's/^/ /') of shader model 2"
done
echo "done"
