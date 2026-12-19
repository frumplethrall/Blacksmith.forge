/*
 * Blacksmith/core/tests/shaders/test_core_polish_custom.metal
 * Build-time AOT test visible function for core_polish custom point-op VFT linking.
 */
#include <metal_stdlib>
using namespace metal;

[[visible]] half4 test_green_boost(half4 px, constant float *p) {
    return half4(px.r, clamp(px.g + half(p[0]), half(0.0h), half(1.0h)), px.b, px.a);
}
