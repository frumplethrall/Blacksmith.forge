#include <metal_stdlib>
using namespace metal;

vertex float4 vs_nib(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    return float4(p[vid % 3u], 0.0f, 1.0f);
}

fragment float4 fs_nib_f(texture2d<float> tf [[texture(0)]]) {
    return tf.read(uint2(0u, 0u));
}

fragment float4 fs_nib_u(texture2d<uint> tu [[texture(0)]]) {
    return float4(tu.read(uint2(0u, 0u))) / 255.0f;
}

kernel void cs_nib_f(texture2d<float> tf [[texture(0)]],
                     device uint *out [[buffer(0)]]) {
    out[0] = (uint)(tf.read(uint2(0u, 0u)).x * 255.0f);
}

kernel void cs_w_nan(texture2d<float, access::write> out [[texture(0)]],
                     uint2 gid [[thread_position_in_grid]]) {
    if (gid.x < 16u && gid.y < 16u) {
        out.write(float4(as_type<float>(0x7FC00000u), 0.0f, 0.0f, 1.0f), gid);
    }
}

kernel void cs_w_inf(texture2d<float, access::write> out [[texture(0)]],
                     uint2 gid [[thread_position_in_grid]]) {
    if (gid.x < 16u && gid.y < 16u) {
        out.write(float4(as_type<float>(0x7F800000u), 0.0f, 0.0f, 1.0f), gid);
    }
}

kernel void cs_w_zero(texture2d<float, access::write> out [[texture(0)]],
                      uint2 gid [[thread_position_in_grid]]) {
    if (gid.x < 16u && gid.y < 16u) {
        out.write(float4(0.0f, 0.0f, 0.0f, 0.0f), gid);
    }
}

kernel void cs_w_ok(texture2d<float, access::write> out [[texture(0)]],
                    uint2 gid [[thread_position_in_grid]]) {
    if (gid.x < 16u && gid.y < 16u) {
        out.write(float4(0.25f, 0.5f, 0.75f, 1.0f), gid);
    }
}

struct DbVOut {
    float4 pos [[position]];
};

vertex DbVOut vs_db(uint vid [[vertex_id]]) {
    float2 p[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    DbVOut o;
    o.pos = float4(p[vid], 0.25f, 1.0f);
    return o;
}

fragment float4 fs_db(constant float4 &col [[buffer(0)]]) {
    return col;
}
