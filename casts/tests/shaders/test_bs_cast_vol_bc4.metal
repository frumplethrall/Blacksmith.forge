#include <metal_stdlib>
using namespace metal;

kernel void cs_write_bc4(texture3d<uint, access::write> vol [[texture(0)]],
                         uint3 gid [[thread_position_in_grid]]) {
    if (gid.x >= vol.get_width() || gid.y >= vol.get_height() || gid.z >= vol.get_depth()) {
        return;
    }
    uint ep = (gid.z + 1u) * 30u;
    uint w0 = (ep & 0xFFu) | ((ep & 0xFFu) << 8);
    vol.write(uint4(w0, 0u, 0u, 0u), gid);
}

kernel void cs_sample_bc4(texture3d<float, access::sample> bc_vol [[texture(0)]],
                          sampler smp [[sampler(0)]],
                          device float *out_vals [[buffer(0)]],
                          uint z [[thread_position_in_grid]]) {
    if (z >= 8u) {
        return;
    }
    float w = (float(z) + 0.5f) / 8.0f;
    out_vals[z] = bc_vol.sample(smp, float3(0.5f, 0.5f, w), level(0.0f)).x;
}

kernel void cs_read_shadow(texture3d<uint, access::read> sh_vol [[texture(0)]],
                           device uint *out_w0 [[buffer(0)]],
                           uint z [[thread_position_in_grid]]) {
    if (z >= 8u) {
        return;
    }
    out_w0[z] = sh_vol.read(uint3(0u, 0u, z)).x;
}
