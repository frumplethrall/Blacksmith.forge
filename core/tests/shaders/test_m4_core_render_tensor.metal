#include <metal_stdlib>
#include <metal_tensor>
using namespace metal;

struct TensorArgs {
    tensor<device float, dextents<int, 2>, tensor_handle> tC;
};

kernel void tensor_matmul(tensor<device float, dextents<int, 2>, tensor_handle> A [[buffer(0)]],
                          tensor<device float, dextents<int, 2>, tensor_handle> B [[buffer(1)]],
                          constant TensorArgs &args [[buffer(2)]],
                          uint2 gid [[thread_position_in_grid]]) {
    if (gid.x >= 16u || gid.y >= 16u) {
        return;
    }
    float acc = 0.0f;
    for (int k = 0; k < 16; k++) {
        acc += A[k, (int)gid.y] * B[(int)gid.x, k];
    }
    args.tC[(int)gid.x, (int)gid.y] = acc;
}
