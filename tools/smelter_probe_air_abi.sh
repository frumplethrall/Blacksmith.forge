#!/usr/bin/env bash
# Blacksmith/tools/smelter_probe_air_abi.sh
# Empirical Metal 4.0 AIR 2.8 (macOS 26+) / AIR 2.9 (macOS 27+) ABI ground-truth probe.
# Compiles targeted reference Metal 4.0 micro-kernels with host `xcrun metal`, validates
# every emitted `.metallib` with `air-validate`, and extracts exact `@air.*` intrinsics,
# opaque struct names, metadata tags, and MTLB `VERS` headers for Layer 3 (`smelter_bitcode`).
set -euo pipefail

STD="${1:-metal4.0}"
MIN_OS="${2:-26.0}"
OUT_DIR="${3:-/tmp/bs_dair_probe_$$}"
CLEANUP=0
if [ $# -lt 3 ]; then CLEANUP=1; fi

mkdir -p "$OUT_DIR"
trap 'if [ "$CLEANUP" -eq 1 ]; then rm -rf "$OUT_DIR"; fi' EXIT

AIR_BIN="$(dirname "$(xcrun --find metal)")"
METAL="$AIR_BIN/metal"
METALLIB="$AIR_BIN/metallib"
OBJDUMP="$AIR_BIN/metal-objdump"
VALIDATE="$AIR_BIN/air-validate"

echo "=== forge_directAIR Metal ABI Probe ==="
echo "Toolchain: $AIR_BIN"
echo "Target:    -std=$STD -mmacos-version-min=$MIN_OS"
echo

write_case() {
    local name="$1"
    cat > "$OUT_DIR/${name}.metal"
}

write_case "01_basic_cs" <<'MSL'
#include <metal_stdlib>
using namespace metal;
kernel void cs_vk(device float *o [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    o[gid] = fma(o[gid], 2.0f, 1.0f);
}
MSL

write_case "02_atomics_barriers" <<'MSL'
#include <metal_stdlib>
#include <metal_atomic>
using namespace metal;
kernel void cs_vk(device atomic_uint *du [[buffer(0)]],
                  device atomic<float> *df [[buffer(1)]],
                  uint lid [[thread_index_in_threadgroup]]) {
    threadgroup atomic_uint tu;
    if (lid == 0u) atomic_store_explicit(&tu, 0u, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    atomic_fetch_add_explicit(&tu, 1u, memory_order_relaxed);
    atomic_thread_fence(mem_flags::mem_device, memory_order_seq_cst, thread_scope_device);
    atomic_fetch_add_explicit(du, 1u, memory_order_relaxed);
    uint exp = 0u;
    atomic_compare_exchange_weak_explicit(du, &exp, 2u, memory_order_relaxed, memory_order_relaxed);
    atomic_fetch_add_explicit(df, 1.5f, memory_order_relaxed);
}
MSL

write_case "03_textures_ext" <<'MSL'
#include <metal_stdlib>
using namespace metal;
kernel void cs_vk(texture1d<float> t1 [[texture(0)]],
                  texture_buffer<uint, access::read> tb [[texture(1)]],
                  texturecube_array<float> tca [[texture(2)]],
                  texture2d_ms<float> tms [[texture(3)]],
                  depth2d<float> td [[texture(4)]],
                  texture2d<uint, access::read_write> trw [[texture(5)]],
                  sampler s [[sampler(0)]],
                  device float4 *out [[buffer(0)]],
                  uint2 gid [[thread_position_in_grid]]) {
    float4 a = t1.sample(s, 0.5f);
    uint4  b = tb.read(gid.x);
    float4 c = tca.sample(s, float3(0.0f, 0.0f, 1.0f), 0u, level(0.0f));
    float4 d = tms.read(gid, 0u);
    float4 e = td.gather_compare(s, float2(0.5f), 0.5f);
    uint4  f = trw.read(gid);
    trw.write(f + b, gid);
    out[gid.x] = a + c + d + e;
}
MSL

write_case "04_bindless_argbuf" <<'MSL'
#include <metal_stdlib>
using namespace metal;
struct Set0 {
    constant float4 *ubo [[id(0)]];
    texture2d<float> tex [[id(1)]];
    sampler smp [[id(2)]];
};
struct BindlessEntry { texture2d<float> t; };
kernel void cs_vk(constant Set0 &s0 [[buffer(4)]],
                  const device BindlessEntry *btex [[buffer(25)]],
                  const device uint *bmap [[buffer(24)]],
                  device float4 *out [[buffer(0)]],
                  uint gid [[thread_position_in_grid]]) {
    float4 a = s0.tex.sample(s0.smp, float2(0.5f), level(0.0f));
    float4 b = btex[bmap[gid]].t.sample(s0.smp, float2(0.5f), level(0.0f));
    out[gid] = a + b + s0.ubo[0];
}
MSL

write_case "05_hw_spec_const" <<'MSL'
#include <metal_stdlib>
using namespace metal;
constant uint kMode [[function_constant(0)]];
constant float kScale [[function_constant(1)]];
kernel void cs_vk(device float *o [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    o[gid] = (kMode != 0u) ? (o[gid] * kScale) : 0.0f;
}
MSL

write_case "06_ray_query" <<'MSL'
#include <metal_stdlib>
using namespace metal;
using namespace metal::raytracing;
kernel void cs_vk(instance_acceleration_structure tlas [[buffer(0)]],
                  device float4 *out [[buffer(1)]],
                  uint gid [[thread_position_in_grid]]) {
    intersection_query<instancing, triangle_data> q;
    intersection_params ip;
    q.reset(ray(float3(0.0f, 0.0f, -1.0f), float3(0.0f, 0.0f, 1.0f), 0.001f, 100.0f), tlas, 0xFFu, ip);
    q.next();
    float t = q.get_committed_distance();
    uint uid = q.get_committed_user_instance_id();
    float2 bary = q.get_committed_triangle_barycentric_coord();
    out[gid] = float4(t, float(uid), bary.x, bary.y);
}
MSL

write_case "07_object_mesh" <<'MSL'
#include <metal_stdlib>
using namespace metal;
struct Payload { float4 p[3]; };
struct VOut { float4 pos [[position]]; float4 col [[user(locn0)]]; };
using MeshT = metal::mesh<VOut, void, 3, 1, topology::triangle>;

[[object]] void obj_vk(object_data Payload &pl [[payload]],
                       mesh_grid_properties mgp,
                       uint tid [[thread_position_in_threadgroup]]) {
    if (tid < 3u) pl.p[tid] = float4(float(tid), 0.0f, 0.0f, 1.0f);
    if (tid == 0u) mgp.set_threadgroups_per_grid(uint3(1u, 1u, 1u));
}

[[mesh]] void mesh_vk(MeshT out_mesh,
                      const object_data Payload &pl [[payload]],
                      uint tid [[thread_position_in_threadgroup]]) {
    if (tid == 0u) out_mesh.set_primitive_count(1u);
    if (tid < 3u) {
        VOut v;
        v.pos = pl.p[tid];
        v.col = float4(1.0f);
        out_mesh.set_vertex(tid, v);
        out_mesh.set_index(tid, tid);
    }
}
MSL

write_case "08_rt_vft_ift" <<'MSL'
#include <metal_stdlib>
using namespace metal;
using namespace metal::raytracing;
[[visible]] float4 rchit_fn(float2 bary, uint uid) {
    return float4(bary, float(uid), 1.0f);
}
[[intersection(triangle, triangle_data, instancing)]]
bool rahit_fn(float2 bary [[barycentric_coord]], uint uid [[user_instance_id]]) {
    return (bary.x + bary.y) > 0.25f && uid != 0u;
}
MSL

fails=0
for src in "$OUT_DIR"/*.metal; do
    bn="$(basename "$src" .metal)"
    air="$OUT_DIR/${bn}.air"
    lib="$OUT_DIR/${bn}.metallib"
    if ! "$METAL" -std="$STD" -mmacos-version-min="$MIN_OS" -c "$src" -o "$air" 2>"$OUT_DIR/${bn}.err"; then
        echo "[FAIL] $bn: metal compile failed: $(head -n 2 "$OUT_DIR/${bn}.err")"
        fails=$((fails + 1))
        continue
    fi
    "$METALLIB" "$air" -o "$lib" 2>>"$OUT_DIR/${bn}.err"
    if ! "$VALIDATE" "$lib" >/dev/null 2>&1; then
        echo "[FAIL] $bn: air-validate failed!"
        fails=$((fails + 1))
        continue
    fi
    ll="$OUT_DIR/${bn}.ll"
    "$OBJDUMP" --disassemble "$air" > "$ll"
    python3 - "$bn" "$ll" "$lib" <<'PY'
import re, struct, sys
bn, ll_path, lib_path = sys.argv[1], sys.argv[2], sys.argv[3]
ll = open(ll_path).read()
lib = open(lib_path, 'rb').read()
triple = re.search(r'target triple = "([^"]+)"', ll)
vers_idx = lib.find(b'VERS')
vers = struct.unpack_from('<4H', lib, vers_idx + 6) if vers_idx >= 0 else ()
intrinsics = sorted(set(re.findall(r'@(air\.[A-Za-z0-9_.$]+)', ll)))
structs = sorted(set(re.findall(r'%(struct\.[A-Za-z0-9_.$]+)', ll)))
stages = sorted(set(re.findall(r'!(air\.(?:vertex|fragment|kernel|object|mesh|visible_function|intersection_function))\b', ll)))
print(f"[PASS] {bn}: triple={triple.group(1) if triple else '?'} VERS={vers} stages={stages}")
if structs:
    print(f"       opaque/structs ({len(structs)}): {', '.join(structs[:10])}")
if intrinsics:
    print(f"       @air.* ({len(intrinsics)}): {', '.join(intrinsics[:12])}" + (f" ... (+{len(intrinsics)-12})" if len(intrinsics) > 12 else ""))
PY
done

echo
echo "SMELTER_ABI_PROBE_SUMMARY: fails=$fails"
exit $fails
