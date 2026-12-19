/*
 * Blacksmith/wine/vk_icd/tests/test_bs_vk_icd_k4_gpu.c
 * Wave K4b/K4c Khronos Vulkan 1.4 ICD + VK_LAYER_KHRONOS_validation + MTL_DEBUG_LAYER=1 GPU tests.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include "vk_icd_nibbler_gate.h"
#include <string.h>

static int g_fails = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "[FAIL] %s (line %d)\n", (msg), __LINE__); g_fails++; } \
    else         { printf("[PASS] %s\n", (msg)); } \
} while (0)

static const uint32_t kT14CompSpv[359] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x0000003Eu, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0005000Fu, 0x00000005u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00060010u, 0x00000004u, 0x00000011u,
    0x00000001u, 0x00000001u, 0x00000001u, 0x00030003u, 0x00000002u, 0x000001C2u, 0x00040005u, 0x00000004u,
    0x6E69616Du, 0x00000000u, 0x00030005u, 0x00000009u, 0x00000063u, 0x00040005u, 0x0000000Cu, 0x49637273u,
    0x0000676Du, 0x00030005u, 0x00000016u, 0x00000075u, 0x00040005u, 0x0000001Cu, 0x4274754Fu, 0x00006675u,
    0x00050006u, 0x0000001Cu, 0x00000000u, 0x61626772u, 0x00000000u, 0x00030005u, 0x0000001Eu, 0x00000000u,
    0x00030047u, 0x0000000Cu, 0x00000018u, 0x00040047u, 0x0000000Cu, 0x00000021u, 0x00000000u, 0x00040047u,
    0x0000000Cu, 0x00000022u, 0x00000000u, 0x00030047u, 0x0000001Cu, 0x00000003u, 0x00050048u, 0x0000001Cu,
    0x00000000u, 0x00000023u, 0x00000000u, 0x00040047u, 0x0000001Eu, 0x00000021u, 0x00000001u, 0x00040047u,
    0x0000001Eu, 0x00000022u, 0x00000000u, 0x00040047u, 0x0000003Du, 0x0000000Bu, 0x00000019u, 0x00020013u,
    0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u,
    0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000007u, 0x00000007u, 0x00090019u,
    0x0000000Au, 0x00000006u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000002u, 0x00000004u,
    0x00040020u, 0x0000000Bu, 0x00000000u, 0x0000000Au, 0x0004003Bu, 0x0000000Bu, 0x0000000Cu, 0x00000000u,
    0x00040015u, 0x0000000Eu, 0x00000020u, 0x00000001u, 0x00040017u, 0x0000000Fu, 0x0000000Eu, 0x00000002u,
    0x0004002Bu, 0x0000000Eu, 0x00000010u, 0x00000000u, 0x0005002Cu, 0x0000000Fu, 0x00000011u, 0x00000010u,
    0x00000010u, 0x00040015u, 0x00000013u, 0x00000020u, 0x00000000u, 0x00040017u, 0x00000014u, 0x00000013u,
    0x00000004u, 0x00040020u, 0x00000015u, 0x00000007u, 0x00000014u, 0x0004002Bu, 0x00000006u, 0x00000018u,
    0x437F0000u, 0x0003001Eu, 0x0000001Cu, 0x00000013u, 0x00040020u, 0x0000001Du, 0x00000002u, 0x0000001Cu,
    0x0004003Bu, 0x0000001Du, 0x0000001Eu, 0x00000002u, 0x0004002Bu, 0x00000013u, 0x0000001Fu, 0x00000000u,
    0x00040020u, 0x00000020u, 0x00000007u, 0x00000013u, 0x0004002Bu, 0x00000013u, 0x00000023u, 0x000000FFu,
    0x0004002Bu, 0x00000013u, 0x00000025u, 0x00000001u, 0x0004002Bu, 0x0000000Eu, 0x00000029u, 0x00000008u,
    0x0004002Bu, 0x00000013u, 0x0000002Cu, 0x00000002u, 0x0004002Bu, 0x0000000Eu, 0x00000030u, 0x00000010u,
    0x0004002Bu, 0x00000013u, 0x00000033u, 0x00000003u, 0x0004002Bu, 0x0000000Eu, 0x00000037u, 0x00000018u,
    0x00040020u, 0x0000003Au, 0x00000002u, 0x00000013u, 0x00040017u, 0x0000003Cu, 0x00000013u, 0x00000003u,
    0x0006002Cu, 0x0000003Cu, 0x0000003Du, 0x00000025u, 0x00000025u, 0x00000025u, 0x00050036u, 0x00000002u,
    0x00000004u, 0x00000000u, 0x00000003u, 0x000200F8u, 0x00000005u, 0x0004003Bu, 0x00000008u, 0x00000009u,
    0x00000007u, 0x0004003Bu, 0x00000015u, 0x00000016u, 0x00000007u, 0x0004003Du, 0x0000000Au, 0x0000000Du,
    0x0000000Cu, 0x00050062u, 0x00000007u, 0x00000012u, 0x0000000Du, 0x00000011u, 0x0003003Eu, 0x00000009u,
    0x00000012u, 0x0004003Du, 0x00000007u, 0x00000017u, 0x00000009u, 0x0005008Eu, 0x00000007u, 0x00000019u,
    0x00000017u, 0x00000018u, 0x0006000Cu, 0x00000007u, 0x0000001Au, 0x00000001u, 0x00000001u, 0x00000019u,
    0x0004006Du, 0x00000014u, 0x0000001Bu, 0x0000001Au, 0x0003003Eu, 0x00000016u, 0x0000001Bu, 0x00050041u,
    0x00000020u, 0x00000021u, 0x00000016u, 0x0000001Fu, 0x0004003Du, 0x00000013u, 0x00000022u, 0x00000021u,
    0x000500C7u, 0x00000013u, 0x00000024u, 0x00000022u, 0x00000023u, 0x00050041u, 0x00000020u, 0x00000026u,
    0x00000016u, 0x00000025u, 0x0004003Du, 0x00000013u, 0x00000027u, 0x00000026u, 0x000500C7u, 0x00000013u,
    0x00000028u, 0x00000027u, 0x00000023u, 0x000500C4u, 0x00000013u, 0x0000002Au, 0x00000028u, 0x00000029u,
    0x000500C5u, 0x00000013u, 0x0000002Bu, 0x00000024u, 0x0000002Au, 0x00050041u, 0x00000020u, 0x0000002Du,
    0x00000016u, 0x0000002Cu, 0x0004003Du, 0x00000013u, 0x0000002Eu, 0x0000002Du, 0x000500C7u, 0x00000013u,
    0x0000002Fu, 0x0000002Eu, 0x00000023u, 0x000500C4u, 0x00000013u, 0x00000031u, 0x0000002Fu, 0x00000030u,
    0x000500C5u, 0x00000013u, 0x00000032u, 0x0000002Bu, 0x00000031u, 0x00050041u, 0x00000020u, 0x00000034u,
    0x00000016u, 0x00000033u, 0x0004003Du, 0x00000013u, 0x00000035u, 0x00000034u, 0x000500C7u, 0x00000013u,
    0x00000036u, 0x00000035u, 0x00000023u, 0x000500C4u, 0x00000013u, 0x00000038u, 0x00000036u, 0x00000037u,
    0x000500C5u, 0x00000013u, 0x00000039u, 0x00000032u, 0x00000038u, 0x00050041u, 0x0000003Au, 0x0000003Bu,
    0x0000001Eu, 0x00000010u, 0x0003003Eu, 0x0000003Bu, 0x00000039u, 0x000100FDu, 0x00010038u,
};

static const uint32_t kK4VsSpv[274] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x00000029u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0007000Fu, 0x00000000u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x0000000Cu, 0x0000001Fu, 0x00030003u,
    0x00000002u, 0x000001C2u, 0x00040005u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00030005u, 0x00000009u,
    0x00000070u, 0x00060005u, 0x0000000Cu, 0x565F6C67u, 0x65747265u, 0x646E4978u, 0x00007865u, 0x00060005u,
    0x0000001Du, 0x505F6C67u, 0x65567265u, 0x78657472u, 0x00000000u, 0x00060006u, 0x0000001Du, 0x00000000u,
    0x505F6C67u, 0x7469736Fu, 0x006E6F69u, 0x00070006u, 0x0000001Du, 0x00000001u, 0x505F6C67u, 0x746E696Fu,
    0x657A6953u, 0x00000000u, 0x00070006u, 0x0000001Du, 0x00000002u, 0x435F6C67u, 0x4470696Cu, 0x61747369u,
    0x0065636Eu, 0x00070006u, 0x0000001Du, 0x00000003u, 0x435F6C67u, 0x446C6C75u, 0x61747369u, 0x0065636Eu,
    0x00030005u, 0x0000001Fu, 0x00000000u, 0x00040047u, 0x0000000Cu, 0x0000000Bu, 0x0000002Au, 0x00030047u,
    0x0000001Du, 0x00000002u, 0x00050048u, 0x0000001Du, 0x00000000u, 0x0000000Bu, 0x00000000u, 0x00050048u,
    0x0000001Du, 0x00000001u, 0x0000000Bu, 0x00000001u, 0x00050048u, 0x0000001Du, 0x00000002u, 0x0000000Bu,
    0x00000003u, 0x00050048u, 0x0000001Du, 0x00000003u, 0x0000000Bu, 0x00000004u, 0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u,
    0x00000006u, 0x00000002u, 0x00040020u, 0x00000008u, 0x00000007u, 0x00000007u, 0x00040015u, 0x0000000Au,
    0x00000020u, 0x00000001u, 0x00040020u, 0x0000000Bu, 0x00000001u, 0x0000000Au, 0x0004003Bu, 0x0000000Bu,
    0x0000000Cu, 0x00000001u, 0x0004002Bu, 0x0000000Au, 0x0000000Eu, 0x00000001u, 0x00020014u, 0x0000000Fu,
    0x0004002Bu, 0x00000006u, 0x00000011u, 0x40400000u, 0x0004002Bu, 0x00000006u, 0x00000012u, 0xBF800000u,
    0x0004002Bu, 0x0000000Au, 0x00000015u, 0x00000002u, 0x00040017u, 0x00000019u, 0x00000006u, 0x00000004u,
    0x00040015u, 0x0000001Au, 0x00000020u, 0x00000000u, 0x0004002Bu, 0x0000001Au, 0x0000001Bu, 0x00000001u,
    0x0004001Cu, 0x0000001Cu, 0x00000006u, 0x0000001Bu, 0x0006001Eu, 0x0000001Du, 0x00000019u, 0x00000006u,
    0x0000001Cu, 0x0000001Cu, 0x00040020u, 0x0000001Eu, 0x00000003u, 0x0000001Du, 0x0004003Bu, 0x0000001Eu,
    0x0000001Fu, 0x00000003u, 0x0004002Bu, 0x0000000Au, 0x00000020u, 0x00000000u, 0x0004002Bu, 0x00000006u,
    0x00000022u, 0x3F000000u, 0x0004002Bu, 0x00000006u, 0x00000023u, 0x3F800000u, 0x00040020u, 0x00000027u,
    0x00000003u, 0x00000019u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200F8u,
    0x00000005u, 0x0004003Bu, 0x00000008u, 0x00000009u, 0x00000007u, 0x0004003Du, 0x0000000Au, 0x0000000Du,
    0x0000000Cu, 0x000500AAu, 0x0000000Fu, 0x00000010u, 0x0000000Du, 0x0000000Eu, 0x000600A9u, 0x00000006u,
    0x00000013u, 0x00000010u, 0x00000011u, 0x00000012u, 0x0004003Du, 0x0000000Au, 0x00000014u, 0x0000000Cu,
    0x000500AAu, 0x0000000Fu, 0x00000016u, 0x00000014u, 0x00000015u, 0x000600A9u, 0x00000006u, 0x00000017u,
    0x00000016u, 0x00000011u, 0x00000012u, 0x00050050u, 0x00000007u, 0x00000018u, 0x00000013u, 0x00000017u,
    0x0003003Eu, 0x00000009u, 0x00000018u, 0x0004003Du, 0x00000007u, 0x00000021u, 0x00000009u, 0x00050051u,
    0x00000006u, 0x00000024u, 0x00000021u, 0x00000000u, 0x00050051u, 0x00000006u, 0x00000025u, 0x00000021u,
    0x00000001u, 0x00070050u, 0x00000019u, 0x00000026u, 0x00000024u, 0x00000025u, 0x00000022u, 0x00000023u,
    0x00050041u, 0x00000027u, 0x00000028u, 0x0000001Fu, 0x00000020u, 0x0003003Eu, 0x00000028u, 0x00000026u,
    0x000100FDu, 0x00010038u,
};

static const uint32_t kK4FsSpv[94] = {
    0x07230203u, 0x00010000u, 0x0008000Bu, 0x0000000Fu, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0006000Fu, 0x00000004u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00000009u, 0x00030010u, 0x00000004u,
    0x00000007u, 0x00030003u, 0x00000002u, 0x000001C2u, 0x00040005u, 0x00000004u, 0x6E69616Du, 0x00000000u,
    0x00030005u, 0x00000009u, 0x0000006Fu, 0x00040047u, 0x00000009u, 0x0000001Eu, 0x00000000u, 0x00020013u,
    0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u,
    0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003Bu,
    0x00000008u, 0x00000009u, 0x00000003u, 0x0004002Bu, 0x00000006u, 0x0000000Au, 0x3E800000u, 0x0004002Bu,
    0x00000006u, 0x0000000Bu, 0x3F000000u, 0x0004002Bu, 0x00000006u, 0x0000000Cu, 0x3F400000u, 0x0004002Bu,
    0x00000006u, 0x0000000Du, 0x3F800000u, 0x0007002Cu, 0x00000007u, 0x0000000Eu, 0x0000000Au, 0x0000000Bu,
    0x0000000Cu, 0x0000000Du, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200F8u,
    0x00000005u, 0x0003003Eu, 0x00000009u, 0x0000000Eu, 0x000100FDu, 0x00010038u,
};

static const uint32_t kP8VsSsboSpv[330] = {
    0x07230203u, 0x00010600u, 0x0008000Bu, 0x0000002Fu, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0008000Fu, 0x00000000u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x0000000Cu, 0x0000001Fu, 0x0000002Bu,
    0x00030003u, 0x00000002u, 0x000001C2u, 0x00040005u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00030005u,
    0x00000009u, 0x00000070u, 0x00060005u, 0x0000000Cu, 0x565F6C67u, 0x65747265u, 0x646E4978u, 0x00007865u,
    0x00060005u, 0x0000001Du, 0x505F6C67u, 0x65567265u, 0x78657472u, 0x00000000u, 0x00060006u, 0x0000001Du,
    0x00000000u, 0x505F6C67u, 0x7469736Fu, 0x006E6F69u, 0x00070006u, 0x0000001Du, 0x00000001u, 0x505F6C67u,
    0x746E696Fu, 0x657A6953u, 0x00000000u, 0x00070006u, 0x0000001Du, 0x00000002u, 0x435F6C67u, 0x4470696Cu,
    0x61747369u, 0x0065636Eu, 0x00070006u, 0x0000001Du, 0x00000003u, 0x435F6C67u, 0x446C6C75u, 0x61747369u,
    0x0065636Eu, 0x00030005u, 0x0000001Fu, 0x00000000u, 0x00040005u, 0x00000029u, 0x4274754Fu, 0x00006675u,
    0x00040006u, 0x00000029u, 0x00000000u, 0x00000076u, 0x00040005u, 0x0000002Bu, 0x6274756Fu, 0x00000000u,
    0x00040047u, 0x0000000Cu, 0x0000000Bu, 0x0000002Au, 0x00030047u, 0x0000001Du, 0x00000002u, 0x00050048u,
    0x0000001Du, 0x00000000u, 0x0000000Bu, 0x00000000u, 0x00050048u, 0x0000001Du, 0x00000001u, 0x0000000Bu,
    0x00000001u, 0x00050048u, 0x0000001Du, 0x00000002u, 0x0000000Bu, 0x00000003u, 0x00050048u, 0x0000001Du,
    0x00000003u, 0x0000000Bu, 0x00000004u, 0x00030047u, 0x00000029u, 0x00000002u, 0x00050048u, 0x00000029u,
    0x00000000u, 0x00000023u, 0x00000000u, 0x00040047u, 0x0000002Bu, 0x00000021u, 0x00000000u, 0x00040047u,
    0x0000002Bu, 0x00000022u, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u,
    0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000002u, 0x00040020u,
    0x00000008u, 0x00000007u, 0x00000007u, 0x00040015u, 0x0000000Au, 0x00000020u, 0x00000001u, 0x00040020u,
    0x0000000Bu, 0x00000001u, 0x0000000Au, 0x0004003Bu, 0x0000000Bu, 0x0000000Cu, 0x00000001u, 0x0004002Bu,
    0x0000000Au, 0x0000000Eu, 0x00000001u, 0x00020014u, 0x0000000Fu, 0x0004002Bu, 0x00000006u, 0x00000011u,
    0x40400000u, 0x0004002Bu, 0x00000006u, 0x00000012u, 0xBF800000u, 0x0004002Bu, 0x0000000Au, 0x00000015u,
    0x00000002u, 0x00040017u, 0x00000019u, 0x00000006u, 0x00000004u, 0x00040015u, 0x0000001Au, 0x00000020u,
    0x00000000u, 0x0004002Bu, 0x0000001Au, 0x0000001Bu, 0x00000001u, 0x0004001Cu, 0x0000001Cu, 0x00000006u,
    0x0000001Bu, 0x0006001Eu, 0x0000001Du, 0x00000019u, 0x00000006u, 0x0000001Cu, 0x0000001Cu, 0x00040020u,
    0x0000001Eu, 0x00000003u, 0x0000001Du, 0x0004003Bu, 0x0000001Eu, 0x0000001Fu, 0x00000003u, 0x0004002Bu,
    0x0000000Au, 0x00000020u, 0x00000000u, 0x0004002Bu, 0x00000006u, 0x00000022u, 0x3F000000u, 0x0004002Bu,
    0x00000006u, 0x00000023u, 0x3F800000u, 0x00040020u, 0x00000027u, 0x00000003u, 0x00000019u, 0x0003001Eu,
    0x00000029u, 0x0000001Au, 0x00040020u, 0x0000002Au, 0x0000000Cu, 0x00000029u, 0x0004003Bu, 0x0000002Au,
    0x0000002Bu, 0x0000000Cu, 0x0004002Bu, 0x0000001Au, 0x0000002Cu, 0xD15CA9D0u, 0x00040020u, 0x0000002Du,
    0x0000000Cu, 0x0000001Au, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200F8u,
    0x00000005u, 0x0004003Bu, 0x00000008u, 0x00000009u, 0x00000007u, 0x0004003Du, 0x0000000Au, 0x0000000Du,
    0x0000000Cu, 0x000500AAu, 0x0000000Fu, 0x00000010u, 0x0000000Du, 0x0000000Eu, 0x000600A9u, 0x00000006u,
    0x00000013u, 0x00000010u, 0x00000011u, 0x00000012u, 0x0004003Du, 0x0000000Au, 0x00000014u, 0x0000000Cu,
    0x000500AAu, 0x0000000Fu, 0x00000016u, 0x00000014u, 0x00000015u, 0x000600A9u, 0x00000006u, 0x00000017u,
    0x00000016u, 0x00000011u, 0x00000012u, 0x00050050u, 0x00000007u, 0x00000018u, 0x00000013u, 0x00000017u,
    0x0003003Eu, 0x00000009u, 0x00000018u, 0x0004003Du, 0x00000007u, 0x00000021u, 0x00000009u, 0x00050051u,
    0x00000006u, 0x00000024u, 0x00000021u, 0x00000000u, 0x00050051u, 0x00000006u, 0x00000025u, 0x00000021u,
    0x00000001u, 0x00070050u, 0x00000019u, 0x00000026u, 0x00000024u, 0x00000025u, 0x00000022u, 0x00000023u,
    0x00050041u, 0x00000027u, 0x00000028u, 0x0000001Fu, 0x00000020u, 0x0003003Eu, 0x00000028u, 0x00000026u,
    0x00050041u, 0x0000002Du, 0x0000002Eu, 0x0000002Bu, 0x00000020u, 0x0003003Eu, 0x0000002Eu, 0x0000002Cu,
    0x000100FDu, 0x00010038u,
};

static const uint32_t kP8VsReadImgSpv[455] = {
    0x07230203u, 0x00010600u, 0x0008000Bu, 0x00000047u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0008000Fu, 0x00000000u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x0000000Cu, 0x0000001Eu, 0x00000040u,
    0x00030003u, 0x00000002u, 0x000001C2u, 0x00040005u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00030005u,
    0x00000009u, 0x00000063u, 0x00040005u, 0x0000000Cu, 0x49637273u, 0x0000676Du, 0x00030005u, 0x00000016u,
    0x00000075u, 0x00040005u, 0x0000001Cu, 0x4274754Fu, 0x00006675u, 0x00050006u, 0x0000001Cu, 0x00000000u,
    0x61626772u, 0x00000000u, 0x00040005u, 0x0000001Eu, 0x6274756Fu, 0x00000000u, 0x00060005u, 0x0000003Eu,
    0x505F6C67u, 0x65567265u, 0x78657472u, 0x00000000u, 0x00060006u, 0x0000003Eu, 0x00000000u, 0x505F6C67u,
    0x7469736Fu, 0x006E6F69u, 0x00070006u, 0x0000003Eu, 0x00000001u, 0x505F6C67u, 0x746E696Fu, 0x657A6953u,
    0x00000000u, 0x00070006u, 0x0000003Eu, 0x00000002u, 0x435F6C67u, 0x4470696Cu, 0x61747369u, 0x0065636Eu,
    0x00070006u, 0x0000003Eu, 0x00000003u, 0x435F6C67u, 0x446C6C75u, 0x61747369u, 0x0065636Eu, 0x00030005u,
    0x00000040u, 0x00000000u, 0x00030047u, 0x0000000Cu, 0x00000018u, 0x00040047u, 0x0000000Cu, 0x00000021u,
    0x00000000u, 0x00040047u, 0x0000000Cu, 0x00000022u, 0x00000000u, 0x00030047u, 0x0000001Cu, 0x00000002u,
    0x00050048u, 0x0000001Cu, 0x00000000u, 0x00000023u, 0x00000000u, 0x00040047u, 0x0000001Eu, 0x00000021u,
    0x00000001u, 0x00040047u, 0x0000001Eu, 0x00000022u, 0x00000000u, 0x00030047u, 0x0000003Eu, 0x00000002u,
    0x00050048u, 0x0000003Eu, 0x00000000u, 0x0000000Bu, 0x00000000u, 0x00050048u, 0x0000003Eu, 0x00000001u,
    0x0000000Bu, 0x00000001u, 0x00050048u, 0x0000003Eu, 0x00000002u, 0x0000000Bu, 0x00000003u, 0x00050048u,
    0x0000003Eu, 0x00000003u, 0x0000000Bu, 0x00000004u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u,
    0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u,
    0x00040020u, 0x00000008u, 0x00000007u, 0x00000007u, 0x00090019u, 0x0000000Au, 0x00000006u, 0x00000001u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000002u, 0x00000004u, 0x00040020u, 0x0000000Bu, 0x00000000u,
    0x0000000Au, 0x0004003Bu, 0x0000000Bu, 0x0000000Cu, 0x00000000u, 0x00040015u, 0x0000000Eu, 0x00000020u,
    0x00000001u, 0x00040017u, 0x0000000Fu, 0x0000000Eu, 0x00000002u, 0x0004002Bu, 0x0000000Eu, 0x00000010u,
    0x000000FFu, 0x0005002Cu, 0x0000000Fu, 0x00000011u, 0x00000010u, 0x00000010u, 0x00040015u, 0x00000013u,
    0x00000020u, 0x00000000u, 0x00040017u, 0x00000014u, 0x00000013u, 0x00000004u, 0x00040020u, 0x00000015u,
    0x00000007u, 0x00000014u, 0x0004002Bu, 0x00000006u, 0x00000018u, 0x437F0000u, 0x0003001Eu, 0x0000001Cu,
    0x00000013u, 0x00040020u, 0x0000001Du, 0x0000000Cu, 0x0000001Cu, 0x0004003Bu, 0x0000001Du, 0x0000001Eu,
    0x0000000Cu, 0x0004002Bu, 0x0000000Eu, 0x0000001Fu, 0x00000000u, 0x0004002Bu, 0x00000013u, 0x00000020u,
    0x00000000u, 0x00040020u, 0x00000021u, 0x00000007u, 0x00000013u, 0x0004002Bu, 0x00000013u, 0x00000024u,
    0x000000FFu, 0x0004002Bu, 0x00000013u, 0x00000026u, 0x00000001u, 0x0004002Bu, 0x0000000Eu, 0x0000002Au,
    0x00000008u, 0x0004002Bu, 0x00000013u, 0x0000002Du, 0x00000002u, 0x0004002Bu, 0x0000000Eu, 0x00000031u,
    0x00000010u, 0x0004002Bu, 0x00000013u, 0x00000034u, 0x00000003u, 0x0004002Bu, 0x0000000Eu, 0x00000038u,
    0x00000018u, 0x00040020u, 0x0000003Bu, 0x0000000Cu, 0x00000013u, 0x0004001Cu, 0x0000003Du, 0x00000006u,
    0x00000026u, 0x0006001Eu, 0x0000003Eu, 0x00000007u, 0x00000006u, 0x0000003Du, 0x0000003Du, 0x00040020u,
    0x0000003Fu, 0x00000003u, 0x0000003Eu, 0x0004003Bu, 0x0000003Fu, 0x00000040u, 0x00000003u, 0x0004002Bu,
    0x00000006u, 0x00000041u, 0x00000000u, 0x0004002Bu, 0x00000006u, 0x00000042u, 0x3F000000u, 0x0004002Bu,
    0x00000006u, 0x00000043u, 0x3F800000u, 0x0007002Cu, 0x00000007u, 0x00000044u, 0x00000041u, 0x00000041u,
    0x00000042u, 0x00000043u, 0x00040020u, 0x00000045u, 0x00000003u, 0x00000007u, 0x00050036u, 0x00000002u,
    0x00000004u, 0x00000000u, 0x00000003u, 0x000200F8u, 0x00000005u, 0x0004003Bu, 0x00000008u, 0x00000009u,
    0x00000007u, 0x0004003Bu, 0x00000015u, 0x00000016u, 0x00000007u, 0x0004003Du, 0x0000000Au, 0x0000000Du,
    0x0000000Cu, 0x00050062u, 0x00000007u, 0x00000012u, 0x0000000Du, 0x00000011u, 0x0003003Eu, 0x00000009u,
    0x00000012u, 0x0004003Du, 0x00000007u, 0x00000017u, 0x00000009u, 0x0005008Eu, 0x00000007u, 0x00000019u,
    0x00000017u, 0x00000018u, 0x0006000Cu, 0x00000007u, 0x0000001Au, 0x00000001u, 0x00000001u, 0x00000019u,
    0x0004006Du, 0x00000014u, 0x0000001Bu, 0x0000001Au, 0x0003003Eu, 0x00000016u, 0x0000001Bu, 0x00050041u,
    0x00000021u, 0x00000022u, 0x00000016u, 0x00000020u, 0x0004003Du, 0x00000013u, 0x00000023u, 0x00000022u,
    0x000500C7u, 0x00000013u, 0x00000025u, 0x00000023u, 0x00000024u, 0x00050041u, 0x00000021u, 0x00000027u,
    0x00000016u, 0x00000026u, 0x0004003Du, 0x00000013u, 0x00000028u, 0x00000027u, 0x000500C7u, 0x00000013u,
    0x00000029u, 0x00000028u, 0x00000024u, 0x000500C4u, 0x00000013u, 0x0000002Bu, 0x00000029u, 0x0000002Au,
    0x000500C5u, 0x00000013u, 0x0000002Cu, 0x00000025u, 0x0000002Bu, 0x00050041u, 0x00000021u, 0x0000002Eu,
    0x00000016u, 0x0000002Du, 0x0004003Du, 0x00000013u, 0x0000002Fu, 0x0000002Eu, 0x000500C7u, 0x00000013u,
    0x00000030u, 0x0000002Fu, 0x00000024u, 0x000500C4u, 0x00000013u, 0x00000032u, 0x00000030u, 0x00000031u,
    0x000500C5u, 0x00000013u, 0x00000033u, 0x0000002Cu, 0x00000032u, 0x00050041u, 0x00000021u, 0x00000035u,
    0x00000016u, 0x00000034u, 0x0004003Du, 0x00000013u, 0x00000036u, 0x00000035u, 0x000500C7u, 0x00000013u,
    0x00000037u, 0x00000036u, 0x00000024u, 0x000500C4u, 0x00000013u, 0x00000039u, 0x00000037u, 0x00000038u,
    0x000500C5u, 0x00000013u, 0x0000003Au, 0x00000033u, 0x00000039u, 0x00050041u, 0x0000003Bu, 0x0000003Cu,
    0x0000001Eu, 0x0000001Fu, 0x0003003Eu, 0x0000003Cu, 0x0000003Au, 0x00050041u, 0x00000045u, 0x00000046u,
    0x00000040u, 0x0000001Fu, 0x0003003Eu, 0x00000046u, 0x00000044u, 0x000100FDu, 0x00010038u,
};

static const uint32_t kP8FsAlphaSpv[138] = {
    0x07230203u, 0x00010600u, 0x0008000Bu, 0x00000015u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0007000Fu, 0x00000004u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00000009u, 0x0000000Eu, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00030003u, 0x00000002u, 0x000001C2u, 0x00040005u, 0x00000004u, 0x6E69616Du,
    0x00000000u, 0x00030005u, 0x00000009u, 0x0000006Fu, 0x00030005u, 0x0000000Cu, 0x00004350u, 0x00050006u,
    0x0000000Cu, 0x00000000u, 0x68706C61u, 0x00000061u, 0x00030005u, 0x0000000Eu, 0x00006370u, 0x00040047u,
    0x00000009u, 0x0000001Eu, 0x00000000u, 0x00030047u, 0x0000000Cu, 0x00000002u, 0x00050048u, 0x0000000Cu,
    0x00000000u, 0x00000023u, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u,
    0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u,
    0x00000008u, 0x00000003u, 0x00000007u, 0x0004003Bu, 0x00000008u, 0x00000009u, 0x00000003u, 0x0004002Bu,
    0x00000006u, 0x0000000Au, 0x3F800000u, 0x0004002Bu, 0x00000006u, 0x0000000Bu, 0x00000000u, 0x0003001Eu,
    0x0000000Cu, 0x00000006u, 0x00040020u, 0x0000000Du, 0x00000009u, 0x0000000Cu, 0x0004003Bu, 0x0000000Du,
    0x0000000Eu, 0x00000009u, 0x00040015u, 0x0000000Fu, 0x00000020u, 0x00000001u, 0x0004002Bu, 0x0000000Fu,
    0x00000010u, 0x00000000u, 0x00040020u, 0x00000011u, 0x00000009u, 0x00000006u, 0x00050036u, 0x00000002u,
    0x00000004u, 0x00000000u, 0x00000003u, 0x000200F8u, 0x00000005u, 0x00050041u, 0x00000011u, 0x00000012u,
    0x0000000Eu, 0x00000010u, 0x0004003Du, 0x00000006u, 0x00000013u, 0x00000012u, 0x00070050u, 0x00000007u,
    0x00000014u, 0x0000000Au, 0x0000000Bu, 0x0000000Bu, 0x00000013u, 0x0003003Eu, 0x00000009u, 0x00000014u,
    0x000100FDu, 0x00010038u,
};

typedef struct k4_vk_ctx {
    void                             *lib;
    VkInstance                        inst;
    VkPhysicalDevice                  pd;
    VkDevice                          dev;
    VkQueue                           q;
    VkPhysicalDeviceMemoryProperties  mp;
    PFN_vkDestroyInstance             DestroyInstance;
    PFN_vkGetPhysicalDeviceProperties2 GetPhysicalDeviceProperties2;
    PFN_vkGetDeviceProcAddr           GetDeviceProcAddr;
    PFN_vkDestroyDevice               DestroyDevice;
    PFN_vkCreateImage                 CreateImage;
    PFN_vkDestroyImage                DestroyImage;
    PFN_vkGetImageMemoryRequirements  GetImageMemoryRequirements;
    PFN_vkBindImageMemory             BindImageMemory;
    PFN_vkCreateImageView             CreateImageView;
    PFN_vkDestroyImageView            DestroyImageView;
    PFN_vkCreateBuffer                CreateBuffer;
    PFN_vkDestroyBuffer               DestroyBuffer;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkBindBufferMemory            BindBufferMemory;
    PFN_vkAllocateMemory              AllocateMemory;
    PFN_vkFreeMemory                  FreeMemory;
    PFN_vkMapMemory                   MapMemory;
    PFN_vkUnmapMemory                 UnmapMemory;
    PFN_vkCreateDescriptorSetLayout   CreateDescriptorSetLayout;
    PFN_vkDestroyDescriptorSetLayout  DestroyDescriptorSetLayout;
    PFN_vkCreateDescriptorPool        CreateDescriptorPool;
    PFN_vkDestroyDescriptorPool       DestroyDescriptorPool;
    PFN_vkAllocateDescriptorSets      AllocateDescriptorSets;
    PFN_vkUpdateDescriptorSets        UpdateDescriptorSets;
    PFN_vkCreatePipelineLayout        CreatePipelineLayout;
    PFN_vkDestroyPipelineLayout       DestroyPipelineLayout;
    PFN_vkCreateShaderModule          CreateShaderModule;
    PFN_vkDestroyShaderModule         DestroyShaderModule;
    PFN_vkCreateComputePipelines      CreateComputePipelines;
    PFN_vkCreateGraphicsPipelines     CreateGraphicsPipelines;
    PFN_vkDestroyPipeline             DestroyPipeline;
    PFN_vkCreateRenderPass            CreateRenderPass;
    PFN_vkCreateRenderPass2           CreateRenderPass2;
    PFN_vkDestroyRenderPass           DestroyRenderPass;
    PFN_vkCreateFramebuffer           CreateFramebuffer;
    PFN_vkDestroyFramebuffer          DestroyFramebuffer;
    PFN_vkCreateQueryPool             CreateQueryPool;
    PFN_vkDestroyQueryPool            DestroyQueryPool;
    PFN_vkGetQueryPoolResults         GetQueryPoolResults;
    PFN_vkCreateCommandPool           CreateCommandPool;
    PFN_vkDestroyCommandPool          DestroyCommandPool;
    PFN_vkAllocateCommandBuffers      AllocateCommandBuffers;
    PFN_vkBeginCommandBuffer          BeginCommandBuffer;
    PFN_vkEndCommandBuffer            EndCommandBuffer;
    PFN_vkCmdPipelineBarrier          CmdPipelineBarrier;
    PFN_vkCmdBindPipeline             CmdBindPipeline;
    PFN_vkCmdBindDescriptorSets       CmdBindDescriptorSets;
    PFN_vkCmdClearColorImage          CmdClearColorImage;
    PFN_vkCmdDispatch                 CmdDispatch;
    PFN_vkCmdBeginRenderPass          CmdBeginRenderPass;
    PFN_vkCmdBeginRenderPass2         CmdBeginRenderPass2;
    PFN_vkCmdEndRenderPass            CmdEndRenderPass;
    PFN_vkCmdEndRenderPass2           CmdEndRenderPass2;
    PFN_vkCmdClearAttachments         CmdClearAttachments;
    PFN_vkCmdBlitImage                CmdBlitImage;
    PFN_vkCmdCopyBufferToImage        CmdCopyBufferToImage;
    PFN_vkCmdBeginRendering           CmdBeginRendering;
    PFN_vkCmdEndRendering             CmdEndRendering;
    PFN_vkCmdSetScissor               CmdSetScissor;
    PFN_vkCmdSetRenderingAttachmentLocations CmdSetRenderingAttachmentLocations;
    PFN_vkCmdSetRasterizerDiscardEnable      CmdSetRasterizerDiscardEnable;
    PFN_vkCmdDraw                     CmdDraw;
    PFN_vkCmdPushConstants            CmdPushConstants;
    PFN_vkCmdResetQueryPool           CmdResetQueryPool;
    PFN_vkCmdBeginQuery               CmdBeginQuery;
    PFN_vkCmdEndQuery                 CmdEndQuery;
    PFN_vkCmdCopyQueryPoolResults     CmdCopyQueryPoolResults;
    PFN_vkCmdExecuteCommands          CmdExecuteCommands;
    PFN_vkCmdFillBuffer               CmdFillBuffer;
    PFN_vkCmdCopyImageToBuffer        CmdCopyImageToBuffer;
    PFN_vkTransitionImageLayout       TransitionImageLayout;
    PFN_vkCopyMemoryToImage           CopyMemoryToImage;
    PFN_vkCopyImageToImage            CopyImageToImage;
    PFN_vkCopyImageToMemory           CopyImageToMemory;
    PFN_vkCreateSampler               CreateSampler;
    PFN_vkDestroySampler              DestroySampler;
    PFN_vkCmdPushDescriptorSet        CmdPushDescriptorSet;
    PFN_vkCmdResolveImage             CmdResolveImage;
    PFN_vkCmdResolveImage2            CmdResolveImage2;
    PFN_vkCmdSetSampleLocationsEXT    CmdSetSampleLocationsEXT;
    PFN_vkCreateFence                 CreateFence;
    PFN_vkDestroyFence                DestroyFence;
    PFN_vkWaitForFences               WaitForFences;
    PFN_vkQueueSubmit                 QueueSubmit;
    PFN_vkQueueWaitIdle               QueueWaitIdle;
} k4_vk_ctx_t;

typedef struct k4_host_buf {
    VkBuffer       buf;
    VkDeviceMemory mem;
    void          *ptr;
    VkDeviceSize   size;
} k4_host_buf_t;

typedef struct k4_img2d {
    VkImage        img;
    VkDeviceMemory mem;
    VkImageView    view;
} k4_img2d_t;

typedef struct k4_simple_gfx {
    k4_img2d_t       rt;
    VkRenderPass     rp;
    VkFramebuffer    fb;
    VkPipelineLayout pl;
    VkShaderModule   vsm;
    VkShaderModule   fsm;
    VkPipeline       pipe;
} k4_simple_gfx_t;

static uint32_t find_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t mask,
                              VkMemoryPropertyFlags want) {
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if ((mask & (1u << i)) && ((mp->memoryTypes[i].propertyFlags & want) == want)) return i;
    }
    return 0xFFFFFFFFu;
}

#define K4_LOAD(c, fn) (c)->fn = (PFN_vk##fn)(c)->GetDeviceProcAddr((c)->dev, "vk" #fn)

static int k4_init_ctx(k4_vk_ctx_t *c) {
    bs_mem_zero(NULL, c, sizeof(*c));
    c->lib = dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
    if (!c->lib) c->lib = dlopen("/opt/homebrew/lib/libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
    CHECK(c->lib != NULL, "open libvulkan");
    if (!c->lib) return 0;

    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(c->lib, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance create_inst = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "k4_gpu", 1, "k4", 1, VK_API_VERSION_1_4 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL };
    CHECK(create_inst(&ici, NULL, &c->inst) == VK_SUCCESS, "create VkInstance 1.4");

    c->DestroyInstance              = (PFN_vkDestroyInstance)gipa(c->inst, "vkDestroyInstance");
    c->GetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(c->inst, "vkGetPhysicalDeviceProperties2");
    c->GetDeviceProcAddr            = (PFN_vkGetDeviceProcAddr)gipa(c->inst, "vkGetDeviceProcAddr");
    PFN_vkEnumeratePhysicalDevices enum_pd = (PFN_vkEnumeratePhysicalDevices)gipa(c->inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceMemoryProperties get_mp =
        (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(c->inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkCreateDevice create_dev = (PFN_vkCreateDevice)gipa(c->inst, "vkCreateDevice");

    uint32_t pd_cnt = 1u;
    CHECK(enum_pd(c->inst, &pd_cnt, &c->pd) == VK_SUCCESS && c->pd != VK_NULL_HANDLE, "enumerate physical device");
    get_mp(c->pd, &c->mp);

    float prio = 1.0f;
    VkPhysicalDeviceFeatures feat;
    bs_mem_zero(NULL, &feat, sizeof(feat));
    feat.vertexPipelineStoresAndAtomics = VK_TRUE;
    VkPhysicalDeviceVulkan14Features f14;
    bs_mem_zero(NULL, &f14, sizeof(f14));
    f14.sType          = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES;
    f14.hostImageCopy  = VK_TRUE;
    f14.pushDescriptor = VK_TRUE;
    const char *dev_exts[1] = { VK_EXT_SAMPLE_LOCATIONS_EXTENSION_NAME };
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f14, 0, 1, &qci, 0, NULL, 1, dev_exts, &feat };
    CHECK(create_dev(c->pd, &dci, NULL, &c->dev) == VK_SUCCESS, "create VkDevice");

    PFN_vkGetDeviceQueue get_q = (PFN_vkGetDeviceQueue)c->GetDeviceProcAddr(c->dev, "vkGetDeviceQueue");
    get_q(c->dev, 0, 0, &c->q);

    K4_LOAD(c, DestroyDevice); K4_LOAD(c, CreateImage); K4_LOAD(c, DestroyImage);
    K4_LOAD(c, GetImageMemoryRequirements); K4_LOAD(c, BindImageMemory);
    K4_LOAD(c, CreateImageView); K4_LOAD(c, DestroyImageView);
    K4_LOAD(c, CreateBuffer); K4_LOAD(c, DestroyBuffer);
    K4_LOAD(c, GetBufferMemoryRequirements); K4_LOAD(c, BindBufferMemory);
    K4_LOAD(c, AllocateMemory); K4_LOAD(c, FreeMemory);
    K4_LOAD(c, MapMemory); K4_LOAD(c, UnmapMemory);
    K4_LOAD(c, CreateDescriptorSetLayout); K4_LOAD(c, DestroyDescriptorSetLayout);
    K4_LOAD(c, CreateDescriptorPool); K4_LOAD(c, DestroyDescriptorPool);
    K4_LOAD(c, AllocateDescriptorSets); K4_LOAD(c, UpdateDescriptorSets);
    K4_LOAD(c, CreatePipelineLayout); K4_LOAD(c, DestroyPipelineLayout);
    K4_LOAD(c, CreateShaderModule); K4_LOAD(c, DestroyShaderModule);
    K4_LOAD(c, CreateComputePipelines); K4_LOAD(c, CreateGraphicsPipelines); K4_LOAD(c, DestroyPipeline);
    K4_LOAD(c, CreateRenderPass); K4_LOAD(c, CreateRenderPass2); K4_LOAD(c, DestroyRenderPass);
    K4_LOAD(c, CreateFramebuffer); K4_LOAD(c, DestroyFramebuffer);
    K4_LOAD(c, CreateQueryPool); K4_LOAD(c, DestroyQueryPool); K4_LOAD(c, GetQueryPoolResults);
    K4_LOAD(c, CreateCommandPool); K4_LOAD(c, DestroyCommandPool);
    K4_LOAD(c, AllocateCommandBuffers); K4_LOAD(c, BeginCommandBuffer); K4_LOAD(c, EndCommandBuffer);
    K4_LOAD(c, CmdPipelineBarrier); K4_LOAD(c, CmdBindPipeline); K4_LOAD(c, CmdBindDescriptorSets);
    K4_LOAD(c, CmdClearColorImage); K4_LOAD(c, CmdDispatch);
    K4_LOAD(c, CmdBeginRenderPass); K4_LOAD(c, CmdBeginRenderPass2);
    K4_LOAD(c, CmdEndRenderPass); K4_LOAD(c, CmdEndRenderPass2); K4_LOAD(c, CmdClearAttachments);
    K4_LOAD(c, CmdBlitImage); K4_LOAD(c, CmdCopyBufferToImage); K4_LOAD(c, CmdBeginRendering);
    K4_LOAD(c, CmdEndRendering); K4_LOAD(c, CmdSetScissor);
    K4_LOAD(c, CmdSetRenderingAttachmentLocations); K4_LOAD(c, CmdSetRasterizerDiscardEnable);
    K4_LOAD(c, CmdDraw); K4_LOAD(c, CmdPushConstants);
    K4_LOAD(c, CmdResetQueryPool); K4_LOAD(c, CmdBeginQuery); K4_LOAD(c, CmdEndQuery);
    K4_LOAD(c, CmdCopyQueryPoolResults); K4_LOAD(c, CmdExecuteCommands); K4_LOAD(c, CmdFillBuffer);
    K4_LOAD(c, CmdCopyImageToBuffer); K4_LOAD(c, TransitionImageLayout);
    K4_LOAD(c, CopyMemoryToImage); K4_LOAD(c, CopyImageToImage); K4_LOAD(c, CopyImageToMemory);
    K4_LOAD(c, CreateSampler); K4_LOAD(c, DestroySampler);
    K4_LOAD(c, CmdPushDescriptorSet); K4_LOAD(c, CmdResolveImage);
    K4_LOAD(c, CmdResolveImage2); K4_LOAD(c, CmdSetSampleLocationsEXT);
    K4_LOAD(c, CreateFence); K4_LOAD(c, DestroyFence); K4_LOAD(c, WaitForFences);
    K4_LOAD(c, QueueSubmit); K4_LOAD(c, QueueWaitIdle);
    return 1;
}

static void k4_destroy_ctx(k4_vk_ctx_t *c) {
    if (c->dev && c->DestroyDevice) c->DestroyDevice(c->dev, NULL);
    if (c->inst && c->DestroyInstance) c->DestroyInstance(c->inst, NULL);
    if (c->lib) dlclose(c->lib);
}

static void k4_create_host_buf(const k4_vk_ctx_t *c, VkDeviceSize sz, VkBufferUsageFlags usage,
                               k4_host_buf_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    out->size = sz;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, sz, usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    c->CreateBuffer(c->dev, &bci, NULL, &out->buf);
    VkMemoryRequirements req;
    c->GetBufferMemoryRequirements(c->dev, out->buf, &req);
    uint32_t mt = find_mem_type(&c->mp, req.memoryTypeBits,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, mt };
    c->AllocateMemory(c->dev, &mai, NULL, &out->mem);
    c->BindBufferMemory(c->dev, out->buf, out->mem, 0);
    c->MapMemory(c->dev, out->mem, 0, sz, 0, &out->ptr);
}

static void k4_destroy_host_buf(const k4_vk_ctx_t *c, k4_host_buf_t *b) {
    if (b->ptr) c->UnmapMemory(c->dev, b->mem);
    if (b->buf) c->DestroyBuffer(c->dev, b->buf, NULL);
    if (b->mem) c->FreeMemory(c->dev, b->mem, NULL);
    bs_mem_zero(NULL, b, sizeof(*b));
}

static void k4_create_img2d(const k4_vk_ctx_t *c, uint32_t w, uint32_t h, VkFormat fmt,
                            VkSampleCountFlagBits samples, VkImageUsageFlags usage, k4_img2d_t *out) {
    bs_mem_zero(NULL, out, sizeof(*out));
    VkImageCreateInfo imci = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, fmt,
        { w, h, 1 }, 1, 1, samples, VK_IMAGE_TILING_OPTIMAL,
        usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
    };
    c->CreateImage(c->dev, &imci, NULL, &out->img);
    VkMemoryRequirements req;
    c->GetImageMemoryRequirements(c->dev, out->img, &req);
    uint32_t mt = find_mem_type(&c->mp, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, mt };
    c->AllocateMemory(c->dev, &mai, NULL, &out->mem);
    c->BindImageMemory(c->dev, out->img, out->mem, 0);
    VkImageAspectFlags asp = VK_IMAGE_ASPECT_COLOR_BIT;
    if (fmt == VK_FORMAT_S8_UINT) asp = VK_IMAGE_ASPECT_STENCIL_BIT;
    else if (fmt == VK_FORMAT_D32_SFLOAT) asp = VK_IMAGE_ASPECT_DEPTH_BIT;
    else if (fmt == VK_FORMAT_D32_SFLOAT_S8_UINT) asp = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    VkImageViewCreateInfo ivci = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, out->img, VK_IMAGE_VIEW_TYPE_2D,
        fmt, {0,0,0,0}, { asp, 0, 1, 0, 1 }
    };
    c->CreateImageView(c->dev, &ivci, NULL, &out->view);
}

static void k4_destroy_img2d(const k4_vk_ctx_t *c, k4_img2d_t *im) {
    if (im->view) c->DestroyImageView(c->dev, im->view, NULL);
    if (im->img)  c->DestroyImage(c->dev, im->img, NULL);
    if (im->mem)  c->FreeMemory(c->dev, im->mem, NULL);
    bs_mem_zero(NULL, im, sizeof(*im));
}

static void k4_create_simple_gfx(const k4_vk_ctx_t *c, uint32_t sz, k4_simple_gfx_t *g) {
    bs_mem_zero(NULL, g, sizeof(*g));
    k4_create_img2d(c, sz, sz, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &g->rt);
    CHECK(g->rt.img != VK_NULL_HANDLE, "K4B3 create RT");

    VkAttachmentDescription att = { 0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference aref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &aref, NULL, NULL, 0, NULL };
    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &att, 1, &sp, 0, NULL };
    c->CreateRenderPass(c->dev, &rpci, NULL, &g->rp);
    VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, g->rp, 1, &g->rt.view, sz, sz, 1 };
    c->CreateFramebuffer(c->dev, &fbci, NULL, &g->fb);

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    c->CreatePipelineLayout(c->dev, &plci, NULL, &g->pl);
    VkShaderModuleCreateInfo vsmci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4VsSpv), kK4VsSpv };
    VkShaderModuleCreateInfo fsmci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4FsSpv), kK4FsSpv };
    c->CreateShaderModule(c->dev, &vsmci, NULL, &g->vsm);
    c->CreateShaderModule(c->dev, &fsmci, NULL, &g->fsm);

    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, g->vsm, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g->fsm, "main", NULL }
    };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkViewport vp = { 0, 0, (float)sz, (float)sz, 0, 1 };
    VkRect2D sc = { {0, 0}, {sz, sz} };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, 1.0f, NULL, VK_FALSE, VK_FALSE };
    VkPipelineColorBlendAttachmentState cba = { VK_FALSE, 0, 0, 0, 0, 0, 0, 0xF };
    VkPipelineColorBlendStateCreateInfo cb_st = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &cba, {0,0,0,0} };
    VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 2, stages, &vi, &ia, NULL, &vps, &rs, &ms, NULL, &cb_st, NULL, g->pl, g->rp, 0, VK_NULL_HANDLE, -1 };
    CHECK(c->CreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpci, NULL, &g->pipe) == VK_SUCCESS, "K4B3 gfx pipe");
}

static void k4_destroy_simple_gfx(const k4_vk_ctx_t *c, k4_simple_gfx_t *g) {
    c->DestroyPipeline(c->dev, g->pipe, NULL);
    c->DestroyShaderModule(c->dev, g->vsm, NULL);
    c->DestroyShaderModule(c->dev, g->fsm, NULL);
    c->DestroyPipelineLayout(c->dev, g->pl, NULL);
    c->DestroyFramebuffer(c->dev, g->fb, NULL);
    c->DestroyRenderPass(c->dev, g->rp, NULL);
    k4_destroy_img2d(c, &g->rt);
}

static void test_k4b1_transfer_dst_rebind(const k4_vk_ctx_t *c) {
    k4_img2d_t img;
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT, &img);
    k4_host_buf_t outb;
    k4_create_host_buf(c, 256u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &outb);
    uint32_t *optr = (uint32_t *)outb.ptr;
    optr[0] = 0xDEADBEEFu;

    VkDescriptorSetLayoutBinding binds[2] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, binds };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    c->CreateDescriptorSetLayout(c->dev, &dslci, NULL, &dsl);
    VkDescriptorPoolSize psizes[2] = {
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 }
    };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 2, psizes };
    VkDescriptorPool dpool = VK_NULL_HANDLE;
    c->CreateDescriptorPool(c->dev, &dpci, NULL, &dpool);
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dpool, 1, &dsl };
    VkDescriptorSet dset = VK_NULL_HANDLE;
    c->AllocateDescriptorSets(c->dev, &dsai, &dset);

    VkDescriptorImageInfo dii = { VK_NULL_HANDLE, img.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo dbi = { outb.buf, 0, 256 };
    VkWriteDescriptorSet ws[2] = {
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, dset, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dii, NULL, NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, dset, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL }
    };
    c->UpdateDescriptorSets(c->dev, 2, ws, 0, NULL);

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE;
    c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    VkShaderModuleCreateInfo smci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kT14CompSpv), kT14CompSpv };
    VkShaderModule sm = VK_NULL_HANDLE;
    c->CreateShaderModule(c->dev, &smci, NULL, &sm);
    VkComputePipelineCreateInfo cpci = {
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", NULL },
        pl, VK_NULL_HANDLE, -1
    };
    VkPipeline pipe = VK_NULL_HANDLE;
    c->CreateComputePipelines(c->dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe);

    VkCommandPoolCreateInfo cmdpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cpool = VK_NULL_HANDLE;
    c->CreateCommandPool(c->dev, &cmdpci, NULL, &cpool);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    c->AllocateCommandBuffers(c->dev, &cbai, &cb);

    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &cbbi);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    c->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &dset, 0, NULL);
    VkImageSubresourceRange srr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier b1 = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img.img, srr
    };
    c->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkClearColorValue cc = { .float32 = { 1.0f, 0.25f, 0.5f, 1.0f } };
    c->CmdClearColorImage(cb, img.img, VK_IMAGE_LAYOUT_GENERAL, &cc, 1, &srr);
    VkImageMemoryBarrier b2 = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img.img, srr
    };
    c->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
    c->CmdDispatch(cb, 1, 1, 1);
    c->EndCommandBuffer(cb);

    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    VkFence fence = VK_NULL_HANDLE;
    c->CreateFence(c->dev, &fci, NULL, &fence);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, fence);
    c->WaitForFences(c->dev, 1, &fence, VK_TRUE, 5000000000ull);

    uint32_t got = optr[0];
    uint32_t exp = 255u | (64u << 8) | (128u << 16) | (255u << 24);
    printf("  K4B1 readback=0x%08X expected=0x%08X\n", got, exp);
    CHECK(got == exp, "K4B1 post-bind vkCmdClearColorImage visible without rebind");

    c->DestroyFence(c->dev, fence, NULL);
    c->DestroyCommandPool(c->dev, cpool, NULL);
    c->DestroyPipeline(c->dev, pipe, NULL);
    c->DestroyShaderModule(c->dev, sm, NULL);
    c->DestroyPipelineLayout(c->dev, pl, NULL);
    c->DestroyDescriptorPool(c->dev, dpool, NULL);
    c->DestroyDescriptorSetLayout(c->dev, dsl, NULL);
    k4_destroy_host_buf(c, &outb);
    k4_destroy_img2d(c, &img);
}

static void test_k4b3_queries(const k4_vk_ctx_t *c) {
    k4_simple_gfx_t g;
    k4_create_simple_gfx(c, 32u, &g);
    VkQueryPoolCreateInfo qpci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_OCCLUSION, 4, 0 };
    VkQueryPool qp = VK_NULL_HANDLE;
    c->CreateQueryPool(c->dev, &qpci, NULL, &qp);
    k4_host_buf_t qbuf;
    k4_create_host_buf(c, 256u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &qbuf);
    uint32_t *qptr = (uint32_t *)qbuf.ptr;

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    VkCommandPool cpool = VK_NULL_HANDLE;
    c->CreateCommandPool(c->dev, &cpci, NULL, &cpool);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, 0, NULL };
    VkClearValue cv = { .color = { .float32 = { 0, 0, 0, 1 } } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, g.rp, g.fb, { {0, 0}, {32, 32} }, 1, &cv };
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };

    c->BeginCommandBuffer(cb, &cbbi);
    c->CmdResetQueryPool(cb, qp, 0, 4);
    c->EndCommandBuffer(cb);
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);
    uint32_t r_a[2] = { 0xCAFEBABEu, 0x12345678u };
    VkResult vr_a = c->GetQueryPoolResults(c->dev, qp, 0, 1, sizeof(r_a), r_a, 8, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    CHECK(vr_a == VK_NOT_READY && r_a[0] == 0xCAFEBABEu && r_a[1] == 0u,
          "K4B3a reset query returns VK_NOT_READY, avail=0, preserves sentinel");

    c->BeginCommandBuffer(cb, &cbbi);
    c->CmdResetQueryPool(cb, qp, 0, 1);
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.pipe);
    c->CmdBeginQuery(cb, qp, 0, 0);
    c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndQuery(cb, qp, 0);
    c->CmdEndRenderPass(cb);
    c->EndCommandBuffer(cb);
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    uint32_t r_b[2] = { 0u, 0u };
    VkResult vr_b = c->GetQueryPoolResults(c->dev, qp, 0, 1, sizeof(r_b), r_b, 8,
                                           VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    printf("  K4B3b vr=%d val=%u avail=%u\n", (int)vr_b, r_b[0], r_b[1]);
    CHECK(vr_b == VK_SUCCESS && r_b[0] > 0u && r_b[1] == 1u,
          "K4B3b uncommitted frame getQueryPoolResults(WAIT_BIT|AVAIL) flushes GPU and reads >0");

    qptr[0] = 0x11111111u; qptr[1] = 0x22222222u; qptr[2] = 0x33333333u; qptr[3] = 0x44444444u;
    c->BeginCommandBuffer(cb, &cbbi);
    c->CmdResetQueryPool(cb, qp, 1, 2);
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.pipe);
    c->CmdBeginQuery(cb, qp, 1, 0);
    c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndQuery(cb, qp, 1);
    c->CmdEndRenderPass(cb);
    c->CmdCopyQueryPoolResults(cb, qp, 1, 2, qbuf.buf, 0, 8,
                               VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    c->EndCommandBuffer(cb);
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);
    printf("  K4B3c q1=(%u, av=%u) q2=(0x%08X, av=%u)\n", qptr[0], qptr[1], qptr[2], qptr[3]);
    CHECK(qptr[0] > 0u && qptr[1] == 1u && qptr[2] == 0x33333333u && qptr[3] == 0u,
          "K4B3c same-CB GPU vkCmdCopyQueryPoolResults 32b+AVAIL reads q1>0 and preserves reset q2");

    c->BeginCommandBuffer(cb, &cbbi);
    c->CmdResetQueryPool(cb, qp, 3, 1);
    c->CmdBeginQuery(cb, qp, 3, 0);
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g.pipe);
    c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndRenderPass(cb);
    c->CmdEndQuery(cb, qp, 3);
    c->EndCommandBuffer(cb);
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);
    uint32_t r_d = 0u;
    VkResult vr_d = c->GetQueryPoolResults(c->dev, qp, 3, 1, sizeof(r_d), &r_d, 4, VK_QUERY_RESULT_WAIT_BIT);
    printf("  K4B3d vr=%d val=%u\n", (int)vr_d, r_d);
    CHECK(vr_d == VK_SUCCESS && r_d > 0u, "K4B3d pre-renderpass vkCmdBeginQuery counts samples inside pass");

    c->DestroyCommandPool(c->dev, cpool, NULL);
    k4_destroy_host_buf(c, &qbuf);
    c->DestroyQueryPool(c->dev, qp, NULL);
    k4_destroy_simple_gfx(c, &g);
}

static void test_k4b4_mesh_limits(const k4_vk_ctx_t *c) {
    if (!c->GetPhysicalDeviceProperties2) return;
    VkPhysicalDeviceMeshShaderPropertiesEXT msp;
    bs_mem_zero(NULL, &msp, sizeof(msp));
    msp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 p2;
    bs_mem_zero(NULL, &p2, sizeof(p2));
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &msp;
    c->GetPhysicalDeviceProperties2(c->pd, &p2);
    CHECK(msp.maxTaskWorkGroupSize[2] >= 128u &&
          msp.maxMeshWorkGroupTotalCount >= (1u << 22) &&
          msp.maxMeshWorkGroupCount[0] >= 65535u &&
          msp.maxMeshWorkGroupCount[1] >= 65535u &&
          msp.maxMeshWorkGroupCount[2] >= 65535u &&
          msp.maxMeshWorkGroupSize[2] >= 128u &&
          msp.maxMeshOutputMemorySize >= 32768u &&
          msp.maxMeshPayloadAndOutputMemorySize >= 48128u &&
          msp.maxMeshOutputComponents >= 128u,
          "K4B4 mesh shader properties meet Khronos spec minimums");
}

static void test_k4b4_secondary_cb_after(const k4_vk_ctx_t *c) {
    k4_host_buf_t b;
    k4_create_host_buf(c, 256u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b);
    uint32_t *p = (uint32_t *)b.ptr;
    p[0] = 0u; p[1] = 0u;
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE;
    c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo pai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBufferAllocateInfo sai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_SECONDARY, 1 };
    VkCommandBuffer pcb = VK_NULL_HANDLE, scb = VK_NULL_HANDLE;
    c->AllocateCommandBuffers(c->dev, &pai, &pcb);
    c->AllocateCommandBuffers(c->dev, &sai, &scb);

    VkCommandBufferInheritanceInfo inh = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, NULL, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, VK_FALSE, 0, 0 };
    VkCommandBufferBeginInfo sbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, &inh };
    c->BeginCommandBuffer(scb, &sbi);
    c->CmdFillBuffer(scb, b.buf, 0, 4, 0xAAAA1111u);
    c->EndCommandBuffer(scb);

    VkCommandBufferBeginInfo pbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(pcb, &pbi);
    c->CmdExecuteCommands(pcb, 1, &scb);
    c->CmdFillBuffer(pcb, b.buf, 4, 4, 0xBBBB2222u);
    c->EndCommandBuffer(pcb);

    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &pcb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);
    CHECK(p[0] == 0xAAAA1111u && p[1] == 0xBBBB2222u,
          "K4B4 commands after vkCmdExecuteCommands execute in primary CB (8B-aligned h.size)");

    c->DestroyCommandPool(c->dev, cp, NULL);
    k4_destroy_host_buf(c, &b);
}

static void test_k4_hic_img_to_img(const k4_vk_ctx_t *c) {
    k4_img2d_t src, dst;
    VkImageUsageFlags u = VK_IMAGE_USAGE_HOST_TRANSFER_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    k4_create_img2d(c, 4u, 4u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, u, &src);
    k4_create_img2d(c, 4u, 4u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, u, &dst);
    VkHostImageLayoutTransitionInfo tr[2] = {
        { VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO, NULL, src.img, VK_IMAGE_LAYOUT_UNDEFINED,
          VK_IMAGE_LAYOUT_GENERAL, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } },
        { VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO, NULL, dst.img, VK_IMAGE_LAYOUT_UNDEFINED,
          VK_IMAGE_LAYOUT_GENERAL, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u } }
    };
    c->TransitionImageLayout(c->dev, 2u, tr);

    uint32_t pat[16];
    for (uint32_t i = 0u; i < 16u; i++) pat[i] = 0xFF001122u + i * 0x00010203u;
    VkMemoryToImageCopy up = {
        VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY, NULL, pat, 0u, 0u,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 4u, 4u, 1u }
    };
    VkCopyMemoryToImageInfo upi = {
        VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO, NULL, 0u, src.img, VK_IMAGE_LAYOUT_GENERAL, 1u, &up
    };
    CHECK(c->CopyMemoryToImage(c->dev, &upi) == VK_SUCCESS, "P6 CopyMemoryToImage src");

    VkImageCopy2 reg = {
        VK_STRUCTURE_TYPE_IMAGE_COPY_2, NULL,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 },
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 4u, 4u, 1u }
    };
    VkCopyImageToImageInfo cii = {
        VK_STRUCTURE_TYPE_COPY_IMAGE_TO_IMAGE_INFO, NULL, 0u,
        src.img, VK_IMAGE_LAYOUT_GENERAL, dst.img, VK_IMAGE_LAYOUT_GENERAL, 1u, &reg
    };
    CHECK(c->CopyImageToImage(c->dev, &cii) == VK_SUCCESS, "P6 CopyImageToImage src->dst");

    k4_host_buf_t rb;
    k4_create_host_buf(c, sizeof(pat), VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    bs_mem_zero(NULL, rb.ptr, sizeof(pat));
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE;
    c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = {
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u
    };
    VkCommandBuffer cb = VK_NULL_HANDLE;
    c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkBufferImageCopy bic = { 0u, 0u, 0u, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 4u, 4u, 1u } };
    c->CmdCopyImageToBuffer(cb, dst.img, VK_IMAGE_LAYOUT_GENERAL, rb.buf, 1u, &bic);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1u, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1u, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);
    CHECK(bs_mem_cmp(rb.ptr, pat, sizeof(pat)) == 0, "P6 vkCopyImageToImage pixels bit-exact");

    c->DestroyCommandPool(c->dev, cp, NULL);
    k4_destroy_host_buf(c, &rb);
    k4_destroy_img2d(c, &dst);
    k4_destroy_img2d(c, &src);
}

static void test_k4_hic_img_to_mem(const k4_vk_ctx_t *c) {
    k4_img2d_t img;
    VkImageUsageFlags u = VK_IMAGE_USAGE_HOST_TRANSFER_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    k4_create_img2d(c, 4u, 4u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, u, &img);
    VkHostImageLayoutTransitionInfo tr = {
        VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO, NULL, img.img,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u }
    };
    c->TransitionImageLayout(c->dev, 1u, &tr);

    uint32_t pat[16];
    for (uint32_t i = 0u; i < 16u; i++) pat[i] = 0xAA005500u + i * 0x01020304u;
    VkMemoryToImageCopy up = {
        VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY, NULL, pat, 0u, 0u,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 4u, 4u, 1u }
    };
    VkCopyMemoryToImageInfo upi = {
        VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO, NULL, 0u, img.img, VK_IMAGE_LAYOUT_GENERAL, 1u, &up
    };
    CHECK(c->CopyMemoryToImage(c->dev, &upi) == VK_SUCCESS, "P7 CopyMemoryToImage");

    uint32_t tight[16];
    bs_mem_zero(NULL, tight, sizeof(tight));
    VkImageToMemoryCopy r_tight = {
        VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY, NULL, tight, 0u, 0u,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 4u, 4u, 1u }
    };
    VkCopyImageToMemoryInfo c_tight = {
        VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO, NULL, 0u, img.img, VK_IMAGE_LAYOUT_GENERAL, 1u, &r_tight
    };
    CHECK(c->CopyImageToMemory(c->dev, &c_tight) == VK_SUCCESS && bs_mem_cmp(tight, pat, sizeof(pat)) == 0,
          "P7 vkCopyImageToMemory tight round-trip bit-exact");

    uint32_t strided[32];
    for (uint32_t i = 0u; i < 32u; i++) strided[i] = 0x5A5A5A5Au;
    VkImageToMemoryCopy r_str = {
        VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY, NULL, strided, 8u, 4u,
        { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 0u, 1u }, { 0, 0, 0 }, { 4u, 4u, 1u }
    };
    VkCopyImageToMemoryInfo c_str = {
        VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO, NULL, 0u, img.img, VK_IMAGE_LAYOUT_GENERAL, 1u, &r_str
    };
    VkResult vr_str = c->CopyImageToMemory(c->dev, &c_str);
    int str_ok = (vr_str == VK_SUCCESS);
    int pad_ok = 1;
    for (uint32_t y = 0u; y < 4u; y++) {
        for (uint32_t x = 0u; x < 4u; x++) {
            if (strided[y * 8u + x] != pat[y * 4u + x]) str_ok = 0;
        }
        for (uint32_t x = 4u; x < 8u; x++) {
            if (strided[y * 8u + x] != 0x5A5A5A5Au) pad_ok = 0;
        }
    }
    CHECK(str_ok && pad_ok,
          "P7 vkCopyImageToMemory custom memoryRowLength=8 round-trip bit-exact and preserves padding");
    k4_destroy_img2d(c, &img);
}

typedef struct k4_gfx_pipe_cfg {
    uint32_t              sz;
    VkSampleCountFlagBits samples;
    VkBool32              raster_discard;
    VkBool32              alpha_to_cov;
    const uint32_t       *vs_spv;
    size_t                vs_bytes;
    const uint32_t       *fs_spv;
    size_t                fs_bytes;
    VkPipelineLayout      pl;
    VkRenderPass          rp;
} k4_gfx_pipe_cfg_t;

static void k4_create_gfx_pipe_ex(const k4_vk_ctx_t *c, const k4_gfx_pipe_cfg_t *cfg,
                                  VkShaderModule *out_vs, VkShaderModule *out_fs, VkPipeline *out_pipe) {
    VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, cfg->vs_bytes, cfg->vs_spv };
    c->CreateShaderModule(c->dev, &vci, NULL, out_vs);
    VkPipelineShaderStageCreateInfo stages[2];
    bs_mem_zero(NULL, stages, sizeof(stages));
    stages[0] = (VkPipelineShaderStageCreateInfo){
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, *out_vs, "main", NULL
    };
    uint32_t scnt = 1u;
    *out_fs = VK_NULL_HANDLE;
    if (cfg->fs_spv && cfg->fs_bytes) {
        VkShaderModuleCreateInfo fci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, cfg->fs_bytes, cfg->fs_spv };
        c->CreateShaderModule(c->dev, &fci, NULL, out_fs);
        stages[1] = (VkPipelineShaderStageCreateInfo){
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, *out_fs, "main", NULL
        };
        scnt = 2u;
    }
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkViewport vp = { 0, 0, (float)cfg->sz, (float)cfg->sz, 0, 1 };
    VkRect2D sc = { {0, 0}, {cfg->sz, cfg->sz} };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, cfg->raster_discard,
        VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f
    };
    VkPipelineMultisampleStateCreateInfo ms = {
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, cfg->samples, VK_FALSE, 1.0f, NULL,
        cfg->alpha_to_cov, VK_FALSE
    };
    VkPipelineColorBlendAttachmentState cba = { VK_FALSE, 0, 0, 0, 0, 0, 0, 0xF };
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &cba, {0,0,0,0} };
    VkGraphicsPipelineCreateInfo gpci = {
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, scnt, stages, &vi, &ia, NULL,
        &vps, &rs, &ms, NULL, &cbs, NULL, cfg->pl, cfg->rp, 0, VK_NULL_HANDLE, -1
    };
    c->CreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1u, &gpci, NULL, out_pipe);
}

static void k4_create_rp_fb(const k4_vk_ctx_t *c, uint32_t sz, VkSampleCountFlagBits samples,
                            VkImageUsageFlags usage, k4_img2d_t *rt, VkRenderPass *rp, VkFramebuffer *fb) {
    k4_create_img2d(c, sz, sz, VK_FORMAT_R8G8B8A8_UNORM, samples, usage, rt);
    VkAttachmentDescription att = {
        0, VK_FORMAT_R8G8B8A8_UNORM, samples, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
    };
    VkAttachmentReference aref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &aref, NULL, NULL, 0, NULL };
    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &att, 1, &sp, 0, NULL };
    c->CreateRenderPass(c->dev, &rpci, NULL, rp);
    VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, *rp, 1, &rt->view, sz, sz, 1 };
    c->CreateFramebuffer(c->dev, &fbci, NULL, fb);
}

static void test_k4b2_raster_discard(const k4_vk_ctx_t *c) {
    k4_img2d_t rt; VkRenderPass rp = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
    k4_create_rp_fb(c, 16u, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &rt, &rp, &fb);
    k4_host_buf_t ssbo, rb;
    k4_create_host_buf(c, 64u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo);
    k4_create_host_buf(c, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    *(uint32_t *)ssbo.ptr = 0u;

    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE; c->CreateDescriptorSetLayout(c->dev, &dslci, NULL, &dsl);
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps };
    VkDescriptorPool dpool = VK_NULL_HANDLE; c->CreateDescriptorPool(c->dev, &dpci, NULL, &dpool);
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dpool, 1, &dsl };
    VkDescriptorSet dset = VK_NULL_HANDLE; c->AllocateDescriptorSets(c->dev, &dsai, &dset);
    VkDescriptorBufferInfo dbi = { ssbo.buf, 0, 64 };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, dset, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL };
    c->UpdateDescriptorSets(c->dev, 1, &w, 0, NULL);

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE; c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    k4_gfx_pipe_cfg_t pcfg = { 16u, VK_SAMPLE_COUNT_1_BIT, VK_TRUE, VK_FALSE, kP8VsSsboSpv, sizeof(kP8VsSsboSpv), kK4FsSpv, sizeof(kK4FsSpv), pl, rp };
    VkShaderModule vs, fs; VkPipeline pipe = VK_NULL_HANDLE;
    k4_create_gfx_pipe_ex(c, &pcfg, &vs, &fs, &pipe);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkClearValue clr = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {16,16} }, 1, &clr };
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    c->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &dset, 0, NULL);
    c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndRenderPass(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
    c->CmdCopyImageToBuffer(cb, rt.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, rb.buf, 1, &bic);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    uint32_t v = *(uint32_t *)ssbo.ptr, px = *(uint32_t *)rb.ptr;
    CHECK(v == 0xD15CA9D0u && px == 0xFF000000u,
          "K4B2 rasterizerDiscardEnable executes VS SSBO write and suppresses FS output");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyPipeline(c->dev, pipe, NULL);
    c->DestroyShaderModule(c->dev, vs, NULL); c->DestroyShaderModule(c->dev, fs, NULL);
    c->DestroyPipelineLayout(c->dev, pl, NULL); c->DestroyDescriptorPool(c->dev, dpool, NULL);
    c->DestroyDescriptorSetLayout(c->dev, dsl, NULL); c->DestroyFramebuffer(c->dev, fb, NULL);
    c->DestroyRenderPass(c->dev, rp, NULL); k4_destroy_img2d(c, &rt);
    k4_destroy_host_buf(c, &rb); k4_destroy_host_buf(c, &ssbo);
}

static void test_k4b2_clear_to_vs_barrier(const k4_vk_ctx_t *c) {
    k4_img2d_t img, rt; VkRenderPass rp = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
    k4_create_img2d(c, 256u, 256u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT, &img);
    k4_create_rp_fb(c, 16u, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &rt, &rp, &fb);
    k4_host_buf_t ssbo;
    k4_create_host_buf(c, 64u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &ssbo);
    *(uint32_t *)ssbo.ptr = 0xDEADBEEFu;

    VkDescriptorSetLayoutBinding bs[2] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo dslci = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, bs };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE; c->CreateDescriptorSetLayout(c->dev, &dslci, NULL, &dsl);
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo dpci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 2, ps };
    VkDescriptorPool dpool = VK_NULL_HANDLE; c->CreateDescriptorPool(c->dev, &dpci, NULL, &dpool);
    VkDescriptorSetAllocateInfo dsai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dpool, 1, &dsl };
    VkDescriptorSet dset = VK_NULL_HANDLE; c->AllocateDescriptorSets(c->dev, &dsai, &dset);
    VkDescriptorImageInfo dii = { VK_NULL_HANDLE, img.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo dbi = { ssbo.buf, 0, 64 };
    VkWriteDescriptorSet ws[2] = {
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, dset, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dii, NULL, NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, dset, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL }
    };
    c->UpdateDescriptorSets(c->dev, 2, ws, 0, NULL);

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE; c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    k4_gfx_pipe_cfg_t pcfg = { 16u, VK_SAMPLE_COUNT_1_BIT, VK_TRUE, VK_FALSE, kP8VsReadImgSpv, sizeof(kP8VsReadImgSpv), NULL, 0u, pl, rp };
    VkShaderModule vs, fs; VkPipeline pipe = VK_NULL_HANDLE;
    k4_create_gfx_pipe_ex(c, &pcfg, &vs, &fs, &pipe);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier b0 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img.img, rng };
    c->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b0);
    VkClearColorValue cv = { .float32 = { 0.25f, 0.5f, 0.75f, 1.0f } };
    c->CmdClearColorImage(cb, img.img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rng);
    VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img.img, rng };
    c->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkClearValue clr = { .color = { .float32 = { 0, 0, 0, 1 } } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {16,16} }, 1, &clr };
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    c->CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &dset, 0, NULL);
    c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndRenderPass(cb);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    CHECK(*(uint32_t *)ssbo.ptr == 0xFFBF8040u,
          "K4B2 vkCmdClearColorImage -> TRANSFER->VERTEX_SHADER barrier visible in VS");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyPipeline(c->dev, pipe, NULL);
    c->DestroyShaderModule(c->dev, vs, NULL); c->DestroyPipelineLayout(c->dev, pl, NULL);
    c->DestroyDescriptorPool(c->dev, dpool, NULL); c->DestroyDescriptorSetLayout(c->dev, dsl, NULL);
    c->DestroyFramebuffer(c->dev, fb, NULL); c->DestroyRenderPass(c->dev, rp, NULL);
    k4_destroy_img2d(c, &rt); k4_destroy_img2d(c, &img); k4_destroy_host_buf(c, &ssbo);
}

static void test_k4b3_alpha_to_coverage(const k4_vk_ctx_t *c) {
    k4_img2d_t rt; VkRenderPass rp = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
    k4_create_rp_fb(c, 32u, VK_SAMPLE_COUNT_4_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &rt, &rp, &fb);
    VkPushConstantRange pcr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 };
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pcr };
    VkPipelineLayout pl = VK_NULL_HANDLE; c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    k4_gfx_pipe_cfg_t pcfg = { 32u, VK_SAMPLE_COUNT_4_BIT, VK_FALSE, VK_TRUE, kK4VsSpv, sizeof(kK4VsSpv), kP8FsAlphaSpv, sizeof(kP8FsAlphaSpv), pl, rp };
    VkShaderModule vs, fs; VkPipeline pipe = VK_NULL_HANDLE;
    k4_create_gfx_pipe_ex(c, &pcfg, &vs, &fs, &pipe);

    VkQueryPoolCreateInfo qpci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_OCCLUSION, 2, 0 };
    VkQueryPool qp = VK_NULL_HANDLE; c->CreateQueryPool(c->dev, &qpci, NULL, &qp);
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);

    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    c->CmdResetQueryPool(cb, qp, 0, 2);
    VkClearValue clr = { .color = { .float32 = { 0, 0, 0, 1 } } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {32,32} }, 1, &clr };
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    float a0 = 0.0f, a1 = 1.0f;
    c->CmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &a0);
    c->CmdBeginQuery(cb, qp, 0, 0); c->CmdDraw(cb, 3, 1, 0, 0); c->CmdEndQuery(cb, qp, 0);
    c->CmdPushConstants(cb, pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &a1);
    c->CmdBeginQuery(cb, qp, 1, 0); c->CmdDraw(cb, 3, 1, 0, 0); c->CmdEndQuery(cb, qp, 1);
    c->CmdEndRenderPass(cb);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    uint64_t occ[2] = { 999ull, 0ull };
    VkResult vr = c->GetQueryPoolResults(c->dev, qp, 0, 2, sizeof(occ), occ, sizeof(uint64_t),
                                         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    printf("  K4B3_A2C vr=%d occ(a=0)=%llu occ(a=1)=%llu\n", (int)vr,
           (unsigned long long)occ[0], (unsigned long long)occ[1]);
    CHECK(vr == VK_SUCCESS && occ[0] == 0ull && occ[1] > 0ull,
          "K4B3 alphaToCoverageEnable=VK_TRUE discards alpha=0 samples and passes alpha=1");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyQueryPool(c->dev, qp, NULL);
    c->DestroyPipeline(c->dev, pipe, NULL); c->DestroyShaderModule(c->dev, vs, NULL);
    c->DestroyShaderModule(c->dev, fs, NULL); c->DestroyPipelineLayout(c->dev, pl, NULL);
    c->DestroyFramebuffer(c->dev, fb, NULL); c->DestroyRenderPass(c->dev, rp, NULL);
    k4_destroy_img2d(c, &rt);
}

static void test_k4b5a_ds_resolve_props(const k4_vk_ctx_t *c) {
    if (!c->GetPhysicalDeviceProperties2) return;
    VkPhysicalDeviceDepthStencilResolveProperties dsr;
    bs_mem_fill(NULL, &dsr, (uint8_t)(0xFF), sizeof(dsr));
    dsr.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES;
    dsr.pNext = NULL;
    VkPhysicalDeviceProperties2 p2;
    bs_mem_zero(NULL, &p2, sizeof(p2));
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &dsr;
    c->GetPhysicalDeviceProperties2(c->pd, &p2);
    CHECK((dsr.supportedDepthResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) != 0u &&
          (dsr.supportedStencilResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) != 0u &&
          (dsr.supportedStencilResolveModes & VK_RESOLVE_MODE_AVERAGE_BIT) == 0u &&
          dsr.independentResolveNone == VK_FALSE && dsr.independentResolve == VK_FALSE,
          "K4B5a standalone DepthStencilResolveProperties populated and clean");
}

static void k4_run_ds_resolve_case(const k4_vk_ctx_t *c, VkFormat fmt, VkAttachmentStoreOp ms_store,
                                   VkImageUsageFlags ms_extra_usage, int do_inc_draw,
                                   float clear_d, uint32_t clear_s, float *out_d, uint8_t *out_s) {
    k4_img2d_t ms, rs;
    k4_create_img2d(c, 16u, 16u, fmt, VK_SAMPLE_COUNT_4_BIT,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | ms_extra_usage, &ms);
    k4_create_img2d(c, 16u, 16u, fmt, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT, &rs);
    VkAttachmentDescription2 atts[2] = {
        { VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, NULL, 0, fmt, VK_SAMPLE_COUNT_4_BIT,
          VK_ATTACHMENT_LOAD_OP_CLEAR, ms_store,
          VK_ATTACHMENT_LOAD_OP_CLEAR, ms_store,
          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL },
        { VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, NULL, 0, fmt, VK_SAMPLE_COUNT_1_BIT,
          VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
          VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL }
    };
    VkAttachmentReference2 dref = { VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, NULL, 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 0 };
    VkAttachmentReference2 rref = { VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, NULL, 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 0 };
    VkSubpassDescriptionDepthStencilResolve dsr = {
        VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE, NULL,
        VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, &rref
    };
    VkSubpassDescription2 sp = {
        VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, &dsr, 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0,
        0, NULL, 0, NULL, NULL, &dref, 0, NULL
    };
    VkRenderPassCreateInfo2 rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2, NULL, 0, 2, atts, 1, &sp, 0, NULL, 0, NULL };
    VkRenderPass rp = VK_NULL_HANDLE; c->CreateRenderPass2(c->dev, &rpci, NULL, &rp);
    VkImageView views[2] = { ms.view, rs.view };
    VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 2, views, 16, 16, 1 };
    VkFramebuffer fb = VK_NULL_HANDLE; c->CreateFramebuffer(c->dev, &fbci, NULL, &fb);
    VkPipelineLayout pl = VK_NULL_HANDLE; VkShaderModule vs = VK_NULL_HANDLE; VkPipeline pipe = VK_NULL_HANDLE;
    if (do_inc_draw) {
        VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
        c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
        VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4VsSpv), kK4VsSpv };
        c->CreateShaderModule(c->dev, &vci, NULL, &vs);
        VkPipelineShaderStageCreateInfo stg = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL };
        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
        VkViewport vp = { 0, 0, 16.0f, 16.0f, 0, 1 }; VkRect2D sc = { {0,0}, {16,16} };
        VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
        VkPipelineRasterizationStateCreateInfo ras = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f };
        VkPipelineMultisampleStateCreateInfo msi = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_4_BIT, VK_FALSE, 1.0f, NULL, VK_FALSE, VK_FALSE };
        VkStencilOpState sop = { VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xFFu, 0xFFu, 0u };
        VkPipelineDepthStencilStateCreateInfo dss = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_COMPARE_OP_GREATER, VK_FALSE, VK_TRUE, sop, sop, 0.0f, 1.0f };
        VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 1, &stg, &vi, &ia, NULL, &vps, &ras, &msi, &dss, NULL, NULL, pl, rp, 0, VK_NULL_HANDLE, -1 };
        c->CreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe);
    }
    k4_host_buf_t sbuf, dbuf;
    k4_create_host_buf(c, 16u * 16u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &sbuf);
    k4_create_host_buf(c, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dbuf);
    bs_mem_zero(NULL, sbuf.ptr, 16u * 16u);
    bs_mem_zero(NULL, dbuf.ptr, 16u * 16u * 4u);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkClearValue clr = { .depthStencil = { clear_d, clear_s } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {16,16} }, 1, &clr };
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    if (pipe) { c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); c->CmdDraw(cb, 3, 1, 0, 0); }
    c->CmdEndRenderPass(cb);
    VkBufferImageCopy sbic = { 0, 0, 0, { VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
    c->CmdCopyImageToBuffer(cb, rs.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, sbuf.buf, 1, &sbic);
    if (out_d) {
        VkBufferImageCopy dbic = { 0, 0, 0, { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
        c->CmdCopyImageToBuffer(cb, rs.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dbuf.buf, 1, &dbic);
    }
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    *out_s = ((const uint8_t *)sbuf.ptr)[0];
    if (out_d) *out_d = ((const float *)dbuf.ptr)[0];
    c->DestroyCommandPool(c->dev, cp, NULL);
    if (pipe) c->DestroyPipeline(c->dev, pipe, NULL);
    if (vs) c->DestroyShaderModule(c->dev, vs, NULL);
    if (pl) c->DestroyPipelineLayout(c->dev, pl, NULL);
    c->DestroyFramebuffer(c->dev, fb, NULL);
    c->DestroyRenderPass(c->dev, rp, NULL); k4_destroy_host_buf(c, &sbuf);
    k4_destroy_host_buf(c, &dbuf); k4_destroy_img2d(c, &rs); k4_destroy_img2d(c, &ms);
}

static void k4_run_two_pass_s8(const k4_vk_ctx_t *c, uint8_t *outA, uint8_t *outB) {
    VkImageUsageFlags u = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    k4_img2d_t ms, rsA, rsB;
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_S8_UINT, VK_SAMPLE_COUNT_4_BIT, u, &ms);
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_S8_UINT, VK_SAMPLE_COUNT_1_BIT, u, &rsA);
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_S8_UINT, VK_SAMPLE_COUNT_1_BIT, u, &rsB);
    VkAttachmentDescription2 attsA[2] = {
        { VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, NULL, 0, VK_FORMAT_S8_UINT, VK_SAMPLE_COUNT_4_BIT,
          VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL },
        { VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, NULL, 0, VK_FORMAT_S8_UINT, VK_SAMPLE_COUNT_1_BIT,
          VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL }
    };
    VkAttachmentDescription2 attsB[2] = { attsA[0], attsA[1] };
    attsB[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; attsB[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attsB[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; attsB[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    VkAttachmentReference2 dref = { VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, NULL, 0, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_STENCIL_BIT };
    VkAttachmentReference2 rref = { VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, NULL, 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_STENCIL_BIT };
    VkSubpassDescriptionDepthStencilResolve dsr = { VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE, NULL, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, &rref };
    VkSubpassDescription2 sp = { VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, &dsr, 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 0, NULL, 0, NULL, NULL, &dref, 0, NULL };
    VkRenderPassCreateInfo2 rpciA = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2, NULL, 0, 2, attsA, 1, &sp, 0, NULL, 0, NULL };
    VkRenderPassCreateInfo2 rpciB = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2, NULL, 0, 2, attsB, 1, &sp, 0, NULL, 0, NULL };
    VkRenderPass rpA = VK_NULL_HANDLE, rpB = VK_NULL_HANDLE;
    c->CreateRenderPass2(c->dev, &rpciA, NULL, &rpA); c->CreateRenderPass2(c->dev, &rpciB, NULL, &rpB);
    VkImageView vA[2] = { ms.view, rsA.view }, vB[2] = { ms.view, rsB.view };
    VkFramebufferCreateInfo fbciA = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rpA, 2, vA, 16, 16, 1 };
    VkFramebufferCreateInfo fbciB = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rpB, 2, vB, 16, 16, 1 };
    VkFramebuffer fbA = VK_NULL_HANDLE, fbB = VK_NULL_HANDLE;
    c->CreateFramebuffer(c->dev, &fbciA, NULL, &fbA); c->CreateFramebuffer(c->dev, &fbciB, NULL, &fbB);

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE; c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4VsSpv), kK4VsSpv };
    VkShaderModule vs = VK_NULL_HANDLE; c->CreateShaderModule(c->dev, &vci, NULL, &vs);
    VkPipelineShaderStageCreateInfo stg = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkViewport vp = { 0, 0, 16.0f, 16.0f, 0, 1 }; VkRect2D sc = { {0,0}, {16,16} };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo ras = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, VK_FALSE, 0, 0, 0, 1.0f };
    VkPipelineMultisampleStateCreateInfo msi = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_4_BIT, VK_FALSE, 1.0f, NULL, VK_FALSE, VK_FALSE };
    VkStencilOpState sop = { VK_STENCIL_OP_KEEP, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xFFu, 0xFFu, 0u };
    VkPipelineDepthStencilStateCreateInfo dss = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_COMPARE_OP_GREATER, VK_FALSE, VK_TRUE, sop, sop, 0.0f, 1.0f };
    VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 1, &stg, &vi, &ia, NULL, &vps, &ras, &msi, &dss, NULL, NULL, pl, rpA, 0, VK_NULL_HANDLE, -1 };
    VkPipeline pipe = VK_NULL_HANDLE; c->CreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe);

    k4_host_buf_t bA, bB;
    k4_create_host_buf(c, 256u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &bA);
    k4_create_host_buf(c, 256u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &bB);
    bs_mem_zero(NULL, bA.ptr, 256u); bs_mem_zero(NULL, bB.ptr, 256u);
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkClearValue clrs[2] = { { .depthStencil = { 0.0f, 1u } }, { .depthStencil = { 0.2f, 2u } } };
    VkRenderPassBeginInfo rpbiA = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rpA, fbA, { {0,0}, {16,16} }, 2u, clrs };
    c->CmdBeginRenderPass(cb, &rpbiA, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndRenderPass(cb);
    VkMemoryBarrier mb1 = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT };
    c->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 1, &mb1, 0, NULL, 0, NULL);
    VkRenderPassBeginInfo rpbiB = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rpB, fbB, { {0,0}, {16,16} }, 0, NULL };
    c->CmdBeginRenderPass(cb, &rpbiB, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndRenderPass(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
    c->CmdCopyImageToBuffer(cb, rsA.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bA.buf, 1, &bic);
    c->CmdCopyImageToBuffer(cb, rsB.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bB.buf, 1, &bic);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    *outA = ((const uint8_t *)bA.ptr)[0]; *outB = ((const uint8_t *)bB.ptr)[0];
    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyPipeline(c->dev, pipe, NULL);
    c->DestroyShaderModule(c->dev, vs, NULL); c->DestroyPipelineLayout(c->dev, pl, NULL);
    c->DestroyFramebuffer(c->dev, fbA, NULL); c->DestroyFramebuffer(c->dev, fbB, NULL);
    c->DestroyRenderPass(c->dev, rpA, NULL); c->DestroyRenderPass(c->dev, rpB, NULL);
    k4_destroy_host_buf(c, &bA); k4_destroy_host_buf(c, &bB);
    k4_destroy_img2d(c, &rsA); k4_destroy_img2d(c, &rsB); k4_destroy_img2d(c, &ms);
}

static void test_k4b5b_two_pass_s8_resolve(const k4_vk_ctx_t *c) {
    if (!c->CreateRenderPass2) return;
    int ok = 1;
    uint8_t lastA = 0u, lastB = 0u;
    for (int i = 0; i < 6; i++) {
        uint8_t a = 0u, b = 0u;
        k4_run_two_pass_s8(c, &a, &b);
        lastA = a; lastB = b;
        if (a != 2u || b != 3u) { ok = 0; break; }
    }
    printf("  K4B5b_2pass 6x loop last=(%u,%u)\n", (unsigned)lastA, (unsigned)lastB);
    CHECK(ok, "K4B5b two consecutive S8_UINT Store+Resolve passes in same CB (6/6 deterministic)");
}

static void test_k4b5b_stencil_resolve(const k4_vk_ctx_t *c) {
    if (!c->CreateRenderPass2 || !c->CmdBeginRenderPass2 || !c->CmdEndRenderPass2) return;
    uint8_t s_only = 0u, s_draw = 0u, s_comb = 0u;
    float d_comb = 0.0f;
    k4_run_ds_resolve_case(c, VK_FORMAT_S8_UINT, VK_ATTACHMENT_STORE_OP_DONT_CARE, 0u, 0, 0.5f, 0x5Au, NULL, &s_only);
    k4_run_ds_resolve_case(c, VK_FORMAT_S8_UINT, VK_ATTACHMENT_STORE_OP_STORE,
                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 1, 0.0f, 1u, NULL, &s_draw);
    k4_run_ds_resolve_case(c, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_ATTACHMENT_STORE_OP_DONT_CARE, 0u, 0, 0.25f, 0x3Cu, &d_comb, &s_comb);
    printf("  K4B5b s8_dc=%u s8_draw=%u d32s8_d=%.3f d32s8_s=%u\n",
           (unsigned)s_only, (unsigned)s_draw, d_comb, (unsigned)s_comb);
    CHECK(s_only == 0x5Au && s_draw == 2u, "K4B5b S8_UINT 4x MSAA stencil resolve (clear & stencil-inc draw)");
    CHECK(d_comb > 0.24f && d_comb < 0.26f && s_comb == 0x3Cu,
          "K4B5b D32_SFLOAT_S8_UINT 4x MSAA combined depth+stencil resolve");
    test_k4b5b_two_pass_s8_resolve(c);
}

static void test_k4b5c_uint_subrect_clear(const k4_vk_ctx_t *c) {
    k4_img2d_t rt;
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_R16G16_UINT, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &rt);
    k4_host_buf_t rb;
    k4_create_host_buf(c, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    VkAttachmentDescription att = {
        0, VK_FORMAT_R16G16_UINT, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
    };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ref, NULL, NULL, 0, NULL };
    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &att, 1, &sp, 0, NULL };
    VkRenderPass rp = VK_NULL_HANDLE; c->CreateRenderPass(c->dev, &rpci, NULL, &rp);
    VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 1, &rt.view, 16u, 16u, 1u };
    VkFramebuffer fb = VK_NULL_HANDLE; c->CreateFramebuffer(c->dev, &fbci, NULL, &fb);
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkClearValue cv1 = { .color = { .uint32 = { 1u, 0u, 0u, 0u } } };
    VkRenderPassBeginInfo rpbi1 = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {16,16} }, 1, &cv1 };
    c->CmdBeginRenderPass(cb, &rpbi1, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdEndRenderPass(cb);
    VkClearValue cv2 = { .color = { .uint32 = { 0u, 1u, 0u, 0u } } };
    VkRenderPassBeginInfo rpbi2 = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {2,2}, {12,12} }, 1, &cv2 };
    c->CmdBeginRenderPass(cb, &rpbi2, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdEndRenderPass(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
    c->CmdCopyImageToBuffer(cb, rt.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, rb.buf, 1, &bic);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    const uint16_t *px = (const uint16_t *)rb.ptr;
    uint16_t out_r = px[0], out_g = px[1];
    uint16_t in_r  = px[(4u * 16u + 4u) * 2u], in_g = px[(4u * 16u + 4u) * 2u + 1u];
    printf("  K4B5c out=(%u,%u) in=(%u,%u)\n", out_r, out_g, in_r, in_g);
    CHECK(out_r == 1u && out_g == 0u && in_r == 0u && in_g == 1u,
          "K4B5c R16G16_UINT sub-rect LOAD_OP_CLEAR preserves raw integer bits");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyFramebuffer(c->dev, fb, NULL);
    c->DestroyRenderPass(c->dev, rp, NULL); k4_destroy_host_buf(c, &rb); k4_destroy_img2d(c, &rt);
}

static void test_k4b5d1_3d_2darray_view_layer(const k4_vk_ctx_t *c) {
    VkImageCreateInfo ici = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT,
        VK_IMAGE_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM, { 16u, 16u, 3u }, 1u, 1u, VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE;
    c->CreateImage(c->dev, &ici, NULL, &img);
    VkMemoryRequirements mr; c->GetImageMemoryRequirements(c->dev, img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size,
                                 find_mem_type(&c->mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    c->AllocateMemory(c->dev, &mai, NULL, &mem); c->BindImageMemory(c->dev, img, mem, 0);
    VkImageViewCreateInfo ivci = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D_ARRAY,
        VK_FORMAT_R8G8B8A8_UNORM, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 1u, VK_REMAINING_ARRAY_LAYERS }
    };
    c->CreateImageView(c->dev, &ivci, NULL, &view);

    VkAttachmentDescription att = {
        0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
    };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ref, NULL, NULL, 0, NULL };
    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &att, 1, &sp, 0, NULL };
    VkRenderPass rp = VK_NULL_HANDLE; c->CreateRenderPass(c->dev, &rpci, NULL, &rp);
    VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 1, &view, 16u, 16u, 2u };
    VkFramebuffer fb = VK_NULL_HANDLE; c->CreateFramebuffer(c->dev, &fbci, NULL, &fb);
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE; c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    k4_gfx_pipe_cfg_t pcfg = { 16u, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, VK_FALSE, kK4VsSpv, sizeof(kK4VsSpv), kK4FsSpv, sizeof(kK4FsSpv), pl, rp };
    VkShaderModule vs, fs; VkPipeline pipe = VK_NULL_HANDLE;
    k4_create_gfx_pipe_ex(c, &pcfg, &vs, &fs, &pipe);
    k4_host_buf_t rb; k4_create_host_buf(c, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    bs_mem_zero(NULL, rb.ptr, 16u * 16u * 4u);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkClearValue clr = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 0.0f } } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {16,16} }, 1, &clr };
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndRenderPass(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 1 }, { 16, 16, 1 } };
    c->CmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, rb.buf, 1, &bic);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    const uint8_t *px = (const uint8_t *)rb.ptr;
    printf("  K4B5d1 z1=(%u,%u,%u,%u)\n", px[0], px[1], px[2], px[3]);
    CHECK(px[0] >= 60u && px[0] <= 68u && px[1] >= 124u && px[1] <= 132u && px[3] == 255u,
          "K4B5d1 3D 2D_ARRAY view baseArrayLayer=1 renders to z-slice 1");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyPipeline(c->dev, pipe, NULL);
    c->DestroyShaderModule(c->dev, vs, NULL); c->DestroyShaderModule(c->dev, fs, NULL);
    c->DestroyPipelineLayout(c->dev, pl, NULL); c->DestroyFramebuffer(c->dev, fb, NULL);
    c->DestroyRenderPass(c->dev, rp, NULL); c->DestroyImageView(c->dev, view, NULL);
    c->DestroyImage(c->dev, img, NULL); c->FreeMemory(c->dev, mem, NULL);
    k4_destroy_host_buf(c, &rb);
}

static void test_k4b5d2_clear_att_multilayer(const k4_vk_ctx_t *c) {
    if (!c->CmdClearAttachments) return;
    VkImageCreateInfo ici = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
        { 16u, 16u, 1u }, 1u, 8u, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE;
    c->CreateImage(c->dev, &ici, NULL, &img);
    VkMemoryRequirements mr; c->GetImageMemoryRequirements(c->dev, img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size,
                                 find_mem_type(&c->mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    c->AllocateMemory(c->dev, &mai, NULL, &mem); c->BindImageMemory(c->dev, img, mem, 0);
    VkImageViewCreateInfo ivci = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D_ARRAY,
        VK_FORMAT_R8G8B8A8_UNORM, {0,0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 1u, 5u }
    };
    c->CreateImageView(c->dev, &ivci, NULL, &view);

    VkAttachmentDescription att = {
        0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
    };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ref, NULL, NULL, 0, NULL };
    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &att, 1, &sp, 0, NULL };
    VkRenderPass rp = VK_NULL_HANDLE; c->CreateRenderPass(c->dev, &rpci, NULL, &rp);
    VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 1, &view, 16u, 16u, 5u };
    VkFramebuffer fb = VK_NULL_HANDLE; c->CreateFramebuffer(c->dev, &fbci, NULL, &fb);
    k4_host_buf_t rb; k4_create_host_buf(c, 5u * 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    bs_mem_zero(NULL, rb.ptr, 5u * 16u * 16u * 4u);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkClearValue clr = { .color = { .float32 = { 1.0f, 0.0f, 0.0f, 1.0f } } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {16,16} }, 1, &clr };
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment ca = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, { .color = { .float32 = { 0.0f, 1.0f, 0.0f, 1.0f } } } };
    VkClearRect cr = { { {0,0}, {16,16} }, 1u, 2u };
    c->CmdClearAttachments(cb, 1u, &ca, 1u, &cr);
    c->CmdEndRenderPass(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 5 }, {0,0,0}, {16,16,1} };
    c->CmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, rb.buf, 1, &bic);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    const uint32_t *px = (const uint32_t *)rb.ptr;
    uint32_t L[5];
    for (uint32_t i = 0u; i < 5u; i++) L[i] = px[i * 16u * 16u];
    printf("  K4B5d2 layers=(0x%08X,0x%08X,0x%08X,0x%08X,0x%08X)\n", L[0], L[1], L[2], L[3], L[4]);
    CHECK(L[0] == 0xFF0000FFu && L[1] == 0xFF00FF00u && L[2] == 0xFF00FF00u &&
          L[3] == 0xFF0000FFu && L[4] == 0xFF0000FFu,
          "K4B5d2 multi-layer FB LOAD_OP_CLEAR + vkCmdClearAttachments(base=1,cnt=2)");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyFramebuffer(c->dev, fb, NULL);
    c->DestroyRenderPass(c->dev, rp, NULL); c->DestroyImageView(c->dev, view, NULL);
    c->DestroyImage(c->dev, img, NULL); c->FreeMemory(c->dev, mem, NULL);
    k4_destroy_host_buf(c, &rb);
}

static void k4_create_img3d(const k4_vk_ctx_t *c, uint32_t w, uint32_t h, uint32_t d, VkFormat fmt,
                            VkImageUsageFlags usage, VkImage *out_img, VkDeviceMemory *out_mem) {
    VkImageCreateInfo ici = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_3D, fmt, { w, h, d }, 1u, 1u,
        VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, usage, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED
    };
    c->CreateImage(c->dev, &ici, NULL, out_img);
    VkMemoryRequirements mr; c->GetImageMemoryRequirements(c->dev, *out_img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size,
                                 find_mem_type(&c->mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    c->AllocateMemory(c->dev, &mai, NULL, out_mem);
    c->BindImageMemory(c->dev, *out_img, *out_mem, 0);
}

static void test_k4b5e_blit_3d_linear(const k4_vk_ctx_t *c) {
    if (!c->CmdBlitImage || !c->CmdCopyBufferToImage) return;
    VkImage src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE;
    VkDeviceMemory smem = VK_NULL_HANDLE, dmem = VK_NULL_HANDLE;
    k4_create_img3d(c, 8u, 8u, 4u, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &src, &smem);
    k4_create_img3d(c, 4u, 4u, 2u, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &dst, &dmem);
    k4_host_buf_t stg, rb;
    k4_create_host_buf(c, 8u * 8u * 4u * 4u, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &stg);
    k4_create_host_buf(c, 4u * 4u * 2u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    uint32_t colors[4] = { 0xFF000000u, 0xFFFE0000u, 0xFF00FE00u, 0xFF0000FEu }; /* BGRA8: z0=blk, z1=R254, z2=G254, z3=B254 */
    uint32_t *sp = (uint32_t *)stg.ptr;
    for (uint32_t z = 0u; z < 4u; z++) for (uint32_t i = 0u; i < 64u; i++) sp[z * 64u + i] = colors[z];
    bs_mem_zero(NULL, rb.ptr, 4u * 4u * 2u * 4u);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkBufferImageCopy up = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {8,8,4} };
    c->CmdCopyBufferToImage(cb, stg.buf, src, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &up);
    VkImageBlit bl = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { {0,0,0}, {8,8,4} },
                       { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { {0,0,0}, {4,4,2} } };
    c->CmdBlitImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
    VkBufferImageCopy dn = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {4,4,2} };
    c->CmdCopyImageToBuffer(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1, &dn);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    const uint8_t *p0 = (const uint8_t *)rb.ptr;
    const uint8_t *p1 = p0 + 16u * 4u;
    printf("  K4B5e z0=(B=%u,G=%u,R=%u,A=%u) z1=(B=%u,G=%u,R=%u,A=%u)\n",
           p0[0], p0[1], p0[2], p0[3], p1[0], p1[1], p1[2], p1[3]);
    CHECK(p0[0] <= 2u && p0[1] <= 2u && p0[2] >= 124u && p0[2] <= 130u && p0[3] == 255u &&
          p1[0] >= 124u && p1[0] <= 130u && p1[1] >= 124u && p1[1] <= 130u && p1[2] <= 2u && p1[3] == 255u,
          "K4B5e 3D B8G8R8A8_UNORM VK_FILTER_LINEAR blit interpolates Z slices");

    c->DestroyCommandPool(c->dev, cp, NULL);
    c->DestroyImage(c->dev, dst, NULL); c->FreeMemory(c->dev, dmem, NULL);
    c->DestroyImage(c->dev, src, NULL); c->FreeMemory(c->dev, smem, NULL);
    k4_destroy_host_buf(c, &rb); k4_destroy_host_buf(c, &stg);
}

static void test_k4b5f_msaa_midpass_barrier(const k4_vk_ctx_t *c) {
    if (!c->CmdBeginRendering || !c->CmdEndRendering || !c->CmdSetScissor) return;
    k4_img2d_t ms, res;
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_4_BIT,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT, &ms);
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &res);
    k4_host_buf_t rb; k4_create_host_buf(c, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    bs_mem_zero(NULL, rb.ptr, 16u * 16u * 4u);

    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE; c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4VsSpv), kK4VsSpv };
    VkShaderModuleCreateInfo fci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4FsSpv), kK4FsSpv };
    c->CreateShaderModule(c->dev, &vci, NULL, &vs); c->CreateShaderModule(c->dev, &fci, NULL, &fs);
    VkPipelineShaderStageCreateInfo stg[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL }
    };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkViewport vp = { 0, 0, 16, 16, 0, 1 }; VkRect2D sc = { {0,0}, {16,16} };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, VK_FALSE, 0,0,0, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms_st = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_4_BIT, VK_FALSE, 1.0f, NULL, VK_FALSE, VK_FALSE };
    VkPipelineColorBlendAttachmentState cba = { VK_FALSE, 0,0,0,0,0,0, 0xFu };
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &cba, {0,0,0,0} };
    VkDynamicState ds_arr[1] = { VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 1, ds_arr };
    VkFormat cf = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo prci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &cf, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED };
    VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &prci, 0, 2, stg, &vi, &ia, NULL, &vps, &rs, &ms_st, NULL, &cbs, &dyn, pl, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1 };
    VkPipeline pipe = VK_NULL_HANDLE; c->CreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkRenderingAttachmentInfo ca = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, ms.view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_RESOLVE_MODE_AVERAGE_BIT, res.view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, { .color = { .float32 = { 0, 0, 0, 1 } } }
    };
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, { {0,0}, {16,16} }, 1, 0, 1, &ca, NULL, NULL };
    c->CmdBeginRendering(cb, &ri);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkRect2D scL = { {0,0}, {8,16} }, scR = { {8,0}, {8,16} };
    c->CmdSetScissor(cb, 0, 1, &scL); c->CmdDraw(cb, 3, 1, 0, 0);
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT };
    c->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                          VK_DEPENDENCY_BY_REGION_BIT, 1, &mb, 0, NULL, 0, NULL);
    c->CmdSetScissor(cb, 0, 1, &scR); c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndRendering(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
    c->CmdCopyImageToBuffer(cb, res.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, rb.buf, 1, &bic);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE); c->QueueWaitIdle(c->q);

    const uint8_t *pL = ((const uint8_t *)rb.ptr) + (8u * 16u + 2u) * 4u;
    const uint8_t *pR = ((const uint8_t *)rb.ptr) + (8u * 16u + 12u) * 4u;
    printf("  K4B5f L=(%u,%u,%u,%u) R=(%u,%u,%u,%u)\n", pL[0], pL[1], pL[2], pL[3], pR[0], pR[1], pR[2], pR[3]);
    CHECK(pL[0] >= 60u && pL[0] <= 68u && pL[1] >= 124u && pL[1] <= 132u && pL[3] == 255u &&
          pR[0] >= 60u && pR[0] <= 68u && pR[1] >= 124u && pR[1] <= 132u && pR[3] == 255u,
          "K4B5f 4x MSAA DONT_CARE+AVERAGE resolve survives mid-pass fragment barrier split");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyPipeline(c->dev, pipe, NULL);
    c->DestroyShaderModule(c->dev, vs, NULL); c->DestroyShaderModule(c->dev, fs, NULL);
    c->DestroyPipelineLayout(c->dev, pl, NULL); k4_destroy_host_buf(c, &rb);
    k4_destroy_img2d(c, &res); k4_destroy_img2d(c, &ms);
}

static VkPipeline k4_create_dyn_loc_pipe(const k4_vk_ctx_t *c, VkPipelineLayout pl,
                                         VkShaderModule vs, VkShaderModule fs, const uint32_t locs[2]) {
    VkPipelineShaderStageCreateInfo stg[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL }
    };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkViewport vp = { 0, 0, 16, 16, 0, 1 }; VkRect2D sc = { {0,0}, {16,16} };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, VK_FALSE, 0,0,0, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, 1.0f, NULL, VK_FALSE, VK_FALSE };
    VkPipelineColorBlendAttachmentState cba[2] = { { VK_FALSE, 0,0,0,0,0,0, 0xFu }, { VK_FALSE, 0,0,0,0,0,0, 0xFu } };
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 2, cba, {0,0,0,0} };
    VkFormat fmts[2] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM };
    VkRenderingAttachmentLocationInfo rali = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO, NULL, 2u, locs };
    VkPipelineRenderingCreateInfo prci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, &rali, 0, 2, fmts, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED };
    VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &prci, 0, 2, stg, &vi, &ia, NULL, &vps, &rs, &ms, NULL, &cbs, NULL, pl, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1 };
    VkPipeline p = VK_NULL_HANDLE; c->CreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpci, NULL, &p);
    return p;
}

static void test_k4b5g_dyn_rendering_locs(const k4_vk_ctx_t *c) {
    if (!c->CmdBeginRendering || !c->CmdEndRendering || !c->CmdSetRenderingAttachmentLocations) return;
    k4_img2d_t a0, a1;
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &a0);
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &a1);
    k4_host_buf_t b0, b1;
    k4_create_host_buf(c, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b0);
    k4_create_host_buf(c, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b1);
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE; c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4VsSpv), kK4VsSpv };
    VkShaderModuleCreateInfo fci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4FsSpv), kK4FsSpv };
    c->CreateShaderModule(c->dev, &vci, NULL, &vs); c->CreateShaderModule(c->dev, &fci, NULL, &fs);
    uint32_t loc0[2] = { 0u, VK_ATTACHMENT_UNUSED }, loc1[2] = { VK_ATTACHMENT_UNUSED, 0u };
    VkPipeline p0 = k4_create_dyn_loc_pipe(c, pl, vs, fs, loc0);
    VkPipeline p1 = k4_create_dyn_loc_pipe(c, pl, vs, fs, loc1);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkRenderingAttachmentInfo cas[2] = {
        { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, a0.view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_NULL_HANDLE, 0, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = {0,0,0,1} } } },
        { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, a1.view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_NULL_HANDLE, 0, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, { .color = { .float32 = {0,0,0,1} } } }
    };
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, { {0,0}, {16,16} }, 1, 0, 2, cas, NULL, NULL };
    c->CmdBeginRendering(cb, &ri);
    VkRenderingAttachmentLocationInfo l0 = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO, NULL, 2u, loc0 };
    VkRenderingAttachmentLocationInfo l1 = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_LOCATION_INFO, NULL, 2u, loc1 };
    c->CmdSetRenderingAttachmentLocations(cb, &l0);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p0); c->CmdDraw(cb, 3, 1, 0, 0);
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT };
    c->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &mb, 0, NULL, 0, NULL);
    c->CmdSetRenderingAttachmentLocations(cb, &l1);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p1); c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndRendering(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
    c->CmdCopyImageToBuffer(cb, a0.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, b0.buf, 1, &bic);
    c->CmdCopyImageToBuffer(cb, a1.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, b1.buf, 1, &bic);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE); c->QueueWaitIdle(c->q);

    const uint8_t *px0 = (const uint8_t *)b0.ptr, *px1 = (const uint8_t *)b1.ptr;
    printf("  K4B5g att0=(%u,%u,%u,%u) att1=(%u,%u,%u,%u)\n", px0[0], px0[1], px0[2], px0[3], px1[0], px1[1], px1[2], px1[3]);
    CHECK(px0[0] >= 60u && px0[0] <= 68u && px0[1] >= 124u && px0[1] <= 132u && px0[3] == 255u &&
          px1[0] >= 60u && px1[0] <= 68u && px1[1] >= 124u && px1[1] <= 132u && px1[3] == 255u,
          "K4B5g vkCmdSetRenderingAttachmentLocations remaps output location 0 across Att0 and Att1");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyPipeline(c->dev, p0, NULL); c->DestroyPipeline(c->dev, p1, NULL);
    c->DestroyShaderModule(c->dev, vs, NULL); c->DestroyShaderModule(c->dev, fs, NULL);
    c->DestroyPipelineLayout(c->dev, pl, NULL); k4_destroy_host_buf(c, &b0); k4_destroy_host_buf(c, &b1);
    k4_destroy_img2d(c, &a0); k4_destroy_img2d(c, &a1);
}

static void test_k4b5h_dyn_raster_discard_enable(const k4_vk_ctx_t *c) {
    if (!c->CmdSetRasterizerDiscardEnable) return;
    k4_img2d_t rt; VkRenderPass rp = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
    k4_create_rp_fb(c, 16u, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &rt, &rp, &fb);
    k4_host_buf_t rb; k4_create_host_buf(c, 16u * 16u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE; c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo vci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4VsSpv), kK4VsSpv };
    VkShaderModuleCreateInfo fci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kK4FsSpv), kK4FsSpv };
    c->CreateShaderModule(c->dev, &vci, NULL, &vs); c->CreateShaderModule(c->dev, &fci, NULL, &fs);
    VkPipelineShaderStageCreateInfo stg[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL }
    };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE };
    VkViewport vp = { 0, 0, 16, 16, 0, 1 }; VkRect2D sc = { {0,0}, {16,16} };
    VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_TRUE, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, VK_FALSE, 0,0,0, 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, 1.0f, NULL, VK_FALSE, VK_FALSE };
    VkPipelineColorBlendAttachmentState cba = { VK_FALSE, 0,0,0,0,0,0, 0xFu };
    VkPipelineColorBlendStateCreateInfo cbs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, VK_FALSE, 0, 1, &cba, {0,0,0,0} };
    VkDynamicState ds_arr[1] = { VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE };
    VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 1, ds_arr };
    VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, NULL, 0, 2, stg, &vi, &ia, NULL, &vps, &rs, &ms, NULL, &cbs, &dyn, pl, rp, 0, VK_NULL_HANDLE, -1 };
    VkPipeline pipe = VK_NULL_HANDLE; c->CreateGraphicsPipelines(c->dev, VK_NULL_HANDLE, 1, &gpci, NULL, &pipe);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);
    VkClearValue clr = { .color = { .float32 = { 0, 0, 0, 1 } } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {16,16} }, 1, &clr };
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdSetRasterizerDiscardEnable(cb, VK_FALSE);
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    c->CmdDraw(cb, 3, 1, 0, 0);
    c->CmdEndRenderPass(cb);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
    c->CmdCopyImageToBuffer(cb, rt.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, rb.buf, 1, &bic);
    c->EndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE); c->QueueWaitIdle(c->q);

    const uint8_t *px = (const uint8_t *)rb.ptr;
    printf("  K4B5h dyn_enable_raster=(%u,%u,%u,%u)\n", px[0], px[1], px[2], px[3]);
    CHECK(px[0] >= 60u && px[0] <= 68u && px[1] >= 124u && px[1] <= 132u && px[3] == 255u,
          "K4B5h dynamic VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE ignores static VK_TRUE");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyPipeline(c->dev, pipe, NULL);
    c->DestroyShaderModule(c->dev, vs, NULL); c->DestroyShaderModule(c->dev, fs, NULL);
    c->DestroyPipelineLayout(c->dev, pl, NULL); c->DestroyFramebuffer(c->dev, fb, NULL);
    c->DestroyRenderPass(c->dev, rp, NULL); k4_destroy_host_buf(c, &rb); k4_destroy_img2d(c, &rt);
}

/* Wave F F2a real-GPU proof: vkCmdPushDescriptorSet preserves offset=64 + VK_WHOLE_SIZE
 * buffer range AND sampler binding on Metal 4 compute execution. */
static void test_k4b6_push_desc_whole_size_and_sampler(const k4_vk_ctx_t *c) {
    if (!c->CmdPushDescriptorSet || !c->CreateSampler) return;
    k4_img2d_t img;
    k4_create_img2d(c, 16u, 16u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT, &img);
    k4_host_buf_t outb;
    k4_create_host_buf(c, 512u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &outb);
    uint32_t *optr = (uint32_t *)outb.ptr;
    optr[0]  = 0xDEADBEEFu;
    optr[16] = 0x11223344u; /* byte offset 64 */

    VkSamplerCreateInfo smci;
    bs_mem_zero(NULL, &smci, sizeof(smci));
    smci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    VkSampler smp = VK_NULL_HANDLE;
    c->CreateSampler(c->dev, &smci, NULL, &smp);

    VkDescriptorSetLayoutBinding binds[3] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2, VK_DESCRIPTOR_TYPE_SAMPLER,        1, VK_SHADER_STAGE_COMPUTE_BIT, NULL }
    };
    VkDescriptorSetLayoutCreateInfo dslci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL,
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, 3, binds
    };
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    c->CreateDescriptorSetLayout(c->dev, &dslci, NULL, &dsl);
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE;
    c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    VkShaderModuleCreateInfo smci2 = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(kT14CompSpv), kT14CompSpv };
    VkShaderModule sm = VK_NULL_HANDLE;
    c->CreateShaderModule(c->dev, &smci2, NULL, &sm);
    VkComputePipelineCreateInfo cpci = {
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", NULL },
        pl, VK_NULL_HANDLE, -1
    };
    VkPipeline pipe = VK_NULL_HANDLE;
    c->CreateComputePipelines(c->dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe);

    VkCommandPoolCreateInfo cpci2 = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci2, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);

    VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkClearColorValue cv = { .float32 = { 0.25f, 0.5f, 0.75f, 1.0f } };
    c->CmdClearColorImage(cb, img.img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rng);
    VkImageMemoryBarrier b0 = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
        VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img.img, rng
    };
    c->CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b0);

    VkDescriptorImageInfo dii = { VK_NULL_HANDLE, img.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo dbi = { outb.buf, 64u, VK_WHOLE_SIZE };
    VkDescriptorImageInfo smpi = { smp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
    VkWriteDescriptorSet ws[3] = {
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dii, NULL, NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi, NULL },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &smpi, NULL, NULL }
    };
    c->CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    c->CmdPushDescriptorSet(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 3, ws);
    c->CmdDispatch(cb, 1, 1, 1);
    c->EndCommandBuffer(cb);

    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    CHECK(optr[0] == 0xDEADBEEFu && optr[16] == 0xFFBF8040u,
          "K4B6a vkCmdPushDescriptorSet offset=64 VK_WHOLE_SIZE + sampler GPU exact");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyPipeline(c->dev, pipe, NULL);
    c->DestroyShaderModule(c->dev, sm, NULL); c->DestroyPipelineLayout(c->dev, pl, NULL);
    c->DestroyDescriptorSetLayout(c->dev, dsl, NULL); c->DestroySampler(c->dev, smp, NULL);
    k4_destroy_host_buf(c, &outb); k4_destroy_img2d(c, &img);
}

/* Wave F F3b real-GPU proof: vkCmdResolveImage2 resolves ALL regions (not just region 0). */
static void test_k4b6_resolve_image2_multi_region(const k4_vk_ctx_t *c) {
    if (!c->CmdResolveImage2) return;
    k4_img2d_t ms, dst;
    VkRenderPass rp = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
    k4_create_rp_fb(c, 32u, VK_SAMPLE_COUNT_4_BIT,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &ms, &rp, &fb);
    k4_create_img2d(c, 32u, 32u, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &dst);
    k4_host_buf_t rb;
    k4_create_host_buf(c, 32u * 32u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb);
    bs_mem_zero(NULL, rb.ptr, 32u * 32u * 4u);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb = VK_NULL_HANDLE; c->AllocateCommandBuffers(c->dev, &cbai, &cb);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    c->BeginCommandBuffer(cb, &bi);

    /* Clear entire MS image Red, then clear right half (x=16..31) Green */
    VkClearValue clr = { .color = { .float32 = { 1.0f, 0.0f, 0.0f, 1.0f } } };
    VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {32,32} }, 1, &clr };
    c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    VkClearAttachment catt = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, { .color = { .float32 = { 0.0f, 1.0f, 0.0f, 1.0f } } } };
    VkClearRect crect = { { {16, 0}, {16u, 32u} }, 0u, 1u };
    c->CmdClearAttachments(cb, 1u, &catt, 1u, &crect);
    c->CmdEndRenderPass(cb);

    /* Resolve swapped halves in 2 regions: region 0 Red(0,0)->(16,0), region 1 Green(16,0)->(0,0) */
    VkImageResolve2 regs[2] = {
        { VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2, NULL, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 },
          { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 16, 0, 0 }, { 16u, 32u, 1u } },
        { VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2, NULL, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 16, 0, 0 },
          { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 16u, 32u, 1u } }
    };
    VkResolveImageInfo2 ri2 = {
        VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2, NULL,
        ms.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        dst.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2u, regs
    };
    c->CmdResolveImage2(cb, &ri2);
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {32,32,1} };
    c->CmdCopyImageToBuffer(cb, dst.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.buf, 1u, &bic);
    c->EndCommandBuffer(cb);

    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    c->QueueWaitIdle(c->q);

    const uint32_t *px = (const uint32_t *)rb.ptr;
    uint32_t left  = px[16u * 32u + 8u];  /* expect Green 0xFF00FF00 from region 1 */
    uint32_t right = px[16u * 32u + 24u]; /* expect Red   0xFF0000FF from region 0 */
    CHECK(left == 0xFF00FF00u && right == 0xFF0000FFu,
          "K4B6b vkCmdResolveImage2 4x MSAA 2-region swapped resolve bit-exact");

    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyFramebuffer(c->dev, fb, NULL);
    c->DestroyRenderPass(c->dev, rp, NULL); k4_destroy_host_buf(c, &rb);
    k4_destroy_img2d(c, &dst); k4_destroy_img2d(c, &ms);
}

/* Shared helper: create 16x16 4x MSAA + 1x resolve target, 2-attachment RenderPass, and Framebuffer. */
static void k4_create_msaa_res_rp_fb(const k4_vk_ctx_t *c, VkFormat fmt, VkImageUsageFlags ms_u,
                                     VkAttachmentStoreOp ms_st, k4_img2d_t *ms, k4_img2d_t *res,
                                     VkRenderPass *rp, VkFramebuffer *fb) {
    k4_create_img2d(c, 16u, 16u, fmt, VK_SAMPLE_COUNT_4_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | ms_u, ms);
    k4_create_img2d(c, 16u, 16u, fmt, VK_SAMPLE_COUNT_1_BIT,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, res);
    VkAttachmentDescription atts[2] = {
        { 0, fmt, VK_SAMPLE_COUNT_4_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, ms_st, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
          VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL },
        { 0, fmt, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
          VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL }
    };
    VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL }, rref = { 1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sp = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &cref, &rref, NULL, 0, NULL };
    VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 2, atts, 1, &sp, 0, NULL };
    c->CreateRenderPass(c->dev, &rpci, NULL, rp);
    VkImageView views[2] = { ms->view, res->view };
    VkFramebufferCreateInfo fbci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, *rp, 2, views, 16u, 16u, 1u };
    c->CreateFramebuffer(c->dev, &fbci, NULL, fb);
}

static VkCommandPool k4_alloc_cbs(const k4_vk_ctx_t *c, uint32_t n, VkCommandBuffer *cbs) {
    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0 };
    VkCommandPool cp = VK_NULL_HANDLE; c->CreateCommandPool(c->dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp, VK_COMMAND_BUFFER_LEVEL_PRIMARY, n };
    c->AllocateCommandBuffers(c->dev, &cbai, cbs);
    return cp;
}

/* Wave 1B real-GPU proof: vkCmdSetSampleLocationsEXT valid [0,1), out-of-range guard, and compute/transfer CB safety. */
static void test_k4b7_sample_locations_safety(const k4_vk_ctx_t *c) {
    CHECK(c->CmdSetSampleLocationsEXT != NULL, "K4B7a vkCmdSetSampleLocationsEXT exported");
    if (!c->CmdSetSampleLocationsEXT) return;
    k4_img2d_t ms, res, rt1; VkRenderPass rp_ms = VK_NULL_HANDLE, rp1 = VK_NULL_HANDLE;
    VkFramebuffer fb_ms = VK_NULL_HANDLE, fb1 = VK_NULL_HANDLE;
    k4_create_msaa_res_rp_fb(c, VK_FORMAT_R8G8B8A8_UNORM, 0u, VK_ATTACHMENT_STORE_OP_DONT_CARE, &ms, &res, &rp_ms, &fb_ms);
    k4_create_rp_fb(c, 16u, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &rt1, &rp1, &fb1);
    VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL };
    VkPipelineLayout pl = VK_NULL_HANDLE; c->CreatePipelineLayout(c->dev, &plci, NULL, &pl);
    k4_gfx_pipe_cfg_t cfg4 = { 16u, VK_SAMPLE_COUNT_4_BIT, VK_FALSE, VK_FALSE, kK4VsSpv, sizeof(kK4VsSpv), kK4FsSpv, sizeof(kK4FsSpv), pl, rp_ms };
    k4_gfx_pipe_cfg_t cfg1 = { 16u, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, VK_FALSE, kK4VsSpv, sizeof(kK4VsSpv), kK4FsSpv, sizeof(kK4FsSpv), pl, rp1 };
    VkShaderModule vs4, fs4, vs1, fs1; VkPipeline pipe4 = VK_NULL_HANDLE, pipe1 = VK_NULL_HANDLE;
    k4_create_gfx_pipe_ex(c, &cfg4, &vs4, &fs4, &pipe4); k4_create_gfx_pipe_ex(c, &cfg1, &vs1, &fs1, &pipe1);
    k4_host_buf_t rbs[3], fill_b;
    for (uint32_t k = 0u; k < 3u; k++) { k4_create_host_buf(c, 1024u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rbs[k]); bs_mem_zero(NULL, rbs[k].ptr, 1024u); }
    k4_create_host_buf(c, 64u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &fill_b); bs_mem_zero(NULL, fill_b.ptr, 64u);
    VkCommandBuffer cbs[4]; VkCommandPool cp = k4_alloc_cbs(c, 4u, cbs);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    static const VkSampleLocationEXT kLoc[2][4] = {
        { {0.25f, 0.25f}, {0.75f, 0.25f}, {0.25f, 0.75f}, {0.75f, 0.75f} },
        { {1.0f, -0.25f}, {2.0f, 1.5f},   {-0.5f, 0.5f},  {0.5f, 1.0f} }
    };
    VkClearValue clr = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } };
    VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
    VkRenderPassBeginInfo rpbi_ms = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp_ms, fb_ms, { {0,0}, {16,16} }, 1, &clr };
    VkRenderPassBeginInfo rpbi_1x = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp1, fb1, { {0,0}, {16,16} }, 1, &clr };
    for (uint32_t k = 0u; k < 2u; k++) {
        VkSampleLocationsInfoEXT sl = { VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT, NULL, VK_SAMPLE_COUNT_4_BIT, {1u, 1u}, 4u, kLoc[k] };
        c->BeginCommandBuffer(cbs[k], &bi); c->CmdSetSampleLocationsEXT(cbs[k], &sl);
        c->CmdBeginRenderPass(cbs[k], &rpbi_ms, VK_SUBPASS_CONTENTS_INLINE);
        c->CmdBindPipeline(cbs[k], VK_PIPELINE_BIND_POINT_GRAPHICS, pipe4); c->CmdDraw(cbs[k], 3, 1, 0, 0);
        c->CmdEndRenderPass(cbs[k]);
        c->CmdCopyImageToBuffer(cbs[k], res.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbs[k].buf, 1, &bic);
        c->EndCommandBuffer(cbs[k]);
    }
    VkSampleLocationsInfoEXT sl0 = { VK_STRUCTURE_TYPE_SAMPLE_LOCATIONS_INFO_EXT, NULL, VK_SAMPLE_COUNT_4_BIT, {1u, 1u}, 4u, kLoc[0] };
    c->BeginCommandBuffer(cbs[2], &bi); c->CmdSetSampleLocationsEXT(cbs[2], &sl0); c->CmdFillBuffer(cbs[2], fill_b.buf, 0, 64, 0x5A5A1234u); c->EndCommandBuffer(cbs[2]);
    c->BeginCommandBuffer(cbs[3], &bi); c->CmdBeginRenderPass(cbs[3], &rpbi_1x, VK_SUBPASS_CONTENTS_INLINE);
    c->CmdBindPipeline(cbs[3], VK_PIPELINE_BIND_POINT_GRAPHICS, pipe1); c->CmdDraw(cbs[3], 3, 1, 0, 0); c->CmdEndRenderPass(cbs[3]);
    c->CmdCopyImageToBuffer(cbs[3], rt1.img, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, rbs[2].buf, 1, &bic); c->EndCommandBuffer(cbs[3]);
    for (uint32_t k = 0u; k < 4u; k++) {
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cbs[k], 0, NULL };
        c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE);
    }
    c->QueueWaitIdle(c->q);
    uint32_t p0 = ((const uint32_t *)rbs[0].ptr)[136u], p1 = ((const uint32_t *)rbs[1].ptr)[136u];
    uint32_t p2 = ((const uint32_t *)rbs[2].ptr)[136u], fv = ((const uint32_t *)fill_b.ptr)[0];
    printf("  K4B7a sample_loc ok=0x%08X oob=0x%08X fill=0x%08X post1x=0x%08X\n", p0, p1, fv, p2);
    CHECK(p0 == 0xFFBF8040u && p1 == 0xFFBF8040u && fv == 0x5A5A1234u && p2 == 0xFFBF8040u,
          "K4B7a vkCmdSetSampleLocationsEXT valid/OOB/transfer-CB/post-1x exact pixels & 0 MTL validation errors");
    c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyPipeline(c->dev, pipe4, NULL); c->DestroyPipeline(c->dev, pipe1, NULL);
    c->DestroyShaderModule(c->dev, vs4, NULL); c->DestroyShaderModule(c->dev, fs4, NULL);
    c->DestroyShaderModule(c->dev, vs1, NULL); c->DestroyShaderModule(c->dev, fs1, NULL);
    c->DestroyPipelineLayout(c->dev, pl, NULL); c->DestroyFramebuffer(c->dev, fb_ms, NULL);
    c->DestroyRenderPass(c->dev, rp_ms, NULL); c->DestroyFramebuffer(c->dev, fb1, NULL); c->DestroyRenderPass(c->dev, rp1, NULL);
    for (uint32_t k = 0u; k < 3u; k++) k4_destroy_host_buf(c, &rbs[k]);
    k4_destroy_host_buf(c, &fill_b); k4_destroy_img2d(c, &ms); k4_destroy_img2d(c, &res); k4_destroy_img2d(c, &rt1);
}

/* Wave 1C real-GPU proof: 4x MSAA R16G16B16A16 UINT & SINT RenderPass resolve + vkCmdResolveImage bit-exact pixels. */
static void test_k4b7_int_msaa_resolve(const k4_vk_ctx_t *c) {
    static const struct { VkFormat fmt; const char *tag; int is_sint; uint16_t clr[4]; uint16_t sub[4]; } kCases[2] = {
        { VK_FORMAT_R16G16B16A16_UINT, "R16G16B16A16_UINT", 0, { 1234u, 5678u, 9012u, 65535u }, { 4321u, 8765u, 2109u, 60000u } },
        { VK_FORMAT_R16G16B16A16_SINT, "R16G16B16A16_SINT", 1,
          { (uint16_t)(int16_t)-1234, 5678u, (uint16_t)(int16_t)-9012, 32767u },
          { (uint16_t)(int16_t)-4321, 8765u, (uint16_t)(int16_t)-2109, (uint16_t)(int16_t)-32768 } },
    };
    for (uint32_t ci = 0u; ci < 2u; ci++) {
        k4_img2d_t ms, res_rp, res_cmd; VkRenderPass rp = VK_NULL_HANDLE; VkFramebuffer fb = VK_NULL_HANDLE;
        k4_create_msaa_res_rp_fb(c, kCases[ci].fmt, VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_ATTACHMENT_STORE_OP_STORE, &ms, &res_rp, &rp, &fb);
        k4_create_img2d(c, 16u, 16u, kCases[ci].fmt, VK_SAMPLE_COUNT_1_BIT,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &res_cmd);
        k4_host_buf_t b_rp, b_cmd;
        k4_create_host_buf(c, 2048u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b_rp); bs_mem_zero(NULL, b_rp.ptr, 2048u);
        k4_create_host_buf(c, 2048u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &b_cmd); bs_mem_zero(NULL, b_cmd.ptr, 2048u);
        VkCommandBuffer cb = VK_NULL_HANDLE; VkCommandPool cp = k4_alloc_cbs(c, 1u, &cb);
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        c->BeginCommandBuffer(cb, &bi);
        VkClearValue cv_clr = {0}, cv_sub = {0};
        for (uint32_t k = 0u; k < 4u; k++) {
            if (kCases[ci].is_sint) { cv_clr.color.int32[k] = (int16_t)kCases[ci].clr[k]; cv_sub.color.int32[k] = (int16_t)kCases[ci].sub[k]; }
            else { cv_clr.color.uint32[k] = kCases[ci].clr[k]; cv_sub.color.uint32[k] = kCases[ci].sub[k]; }
        }
        VkRenderPassBeginInfo rpbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, { {0,0}, {16,16} }, 1, &cv_clr };
        c->CmdBeginRenderPass(cb, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        VkClearAttachment catt = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, cv_sub };
        VkClearRect crect = { { {4, 4}, {8u, 8u} }, 0u, 1u };
        c->CmdClearAttachments(cb, 1u, &catt, 1u, &crect);
        c->CmdEndRenderPass(cb);
        VkImageResolve reg = { { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
        c->CmdResolveImage(cb, ms.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, res_cmd.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &reg);
        VkBufferImageCopy bic = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, {0,0,0}, {16,16,1} };
        c->CmdCopyImageToBuffer(cb, res_rp.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b_rp.buf, 1u, &bic);
        c->CmdCopyImageToBuffer(cb, res_cmd.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b_cmd.buf, 1u, &bic);
        c->EndCommandBuffer(cb);
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
        c->QueueSubmit(c->q, 1, &si, VK_NULL_HANDLE); c->QueueWaitIdle(c->q);
        const uint16_t *prp = (const uint16_t *)b_rp.ptr, *pcm = (const uint16_t *)b_cmd.ptr;
        const uint32_t o0 = 17u * 4u, o1 = 136u * 4u;
        int ok = (bs_mem_cmp(prp + o0, kCases[ci].clr, 8u) == 0) && (bs_mem_cmp(prp + o1, kCases[ci].sub, 8u) == 0) &&
                 (bs_mem_cmp(pcm + o0, kCases[ci].clr, 8u) == 0) && (bs_mem_cmp(pcm + o1, kCases[ci].sub, 8u) == 0);
        int s = kCases[ci].is_sint;
        printf("  K4B7b %s rp=(%d,%d,%d,%d)/(%d,%d,%d,%d) cmd=(%d,%d,%d,%d)/(%d,%d,%d,%d)\n", kCases[ci].tag,
               s ? (int)(int16_t)prp[o0] : (int)prp[o0], s ? (int)(int16_t)prp[o0+1] : (int)prp[o0+1],
               s ? (int)(int16_t)prp[o0+2] : (int)prp[o0+2], s ? (int)(int16_t)prp[o0+3] : (int)prp[o0+3],
               s ? (int)(int16_t)prp[o1] : (int)prp[o1], s ? (int)(int16_t)prp[o1+1] : (int)prp[o1+1],
               s ? (int)(int16_t)prp[o1+2] : (int)prp[o1+2], s ? (int)(int16_t)prp[o1+3] : (int)prp[o1+3],
               s ? (int)(int16_t)pcm[o0] : (int)pcm[o0], s ? (int)(int16_t)pcm[o0+1] : (int)pcm[o0+1],
               s ? (int)(int16_t)pcm[o0+2] : (int)pcm[o0+2], s ? (int)(int16_t)pcm[o0+3] : (int)pcm[o0+3],
               s ? (int)(int16_t)pcm[o1] : (int)pcm[o1], s ? (int)(int16_t)pcm[o1+1] : (int)pcm[o1+1],
               s ? (int)(int16_t)pcm[o1+2] : (int)pcm[o1+2], s ? (int)(int16_t)pcm[o1+3] : (int)pcm[o1+3]);
        CHECK(ok, ci == 0u ? "K4B7b 4x MSAA R16G16B16A16_UINT RP+CmdResolveImage bit-exact"
                           : "K4B7b 4x MSAA R16G16B16A16_SINT RP+CmdResolveImage bit-exact");
        c->DestroyCommandPool(c->dev, cp, NULL); c->DestroyFramebuffer(c->dev, fb, NULL); c->DestroyRenderPass(c->dev, rp, NULL);
        k4_destroy_host_buf(c, &b_rp); k4_destroy_host_buf(c, &b_cmd);
        k4_destroy_img2d(c, &res_cmd); k4_destroy_img2d(c, &res_rp); k4_destroy_img2d(c, &ms);
    }
}

int main(void) {
    char nib_dir[128]; (void)vk_icd_nibbler_gate_begin(nib_dir, "k4_gpu");
    k4_vk_ctx_t ctx;
    if (!k4_init_ctx(&ctx)) return 1;
    test_k4b1_transfer_dst_rebind(&ctx);
    test_k4b2_raster_discard(&ctx);
    test_k4b2_clear_to_vs_barrier(&ctx);
    test_k4b3_queries(&ctx);
    test_k4b3_alpha_to_coverage(&ctx);
    test_k4b4_mesh_limits(&ctx);
    test_k4b4_secondary_cb_after(&ctx);
    test_k4_hic_img_to_img(&ctx);
    test_k4_hic_img_to_mem(&ctx);
    test_k4b5a_ds_resolve_props(&ctx);
    test_k4b5b_stencil_resolve(&ctx);
    test_k4b5c_uint_subrect_clear(&ctx);
    test_k4b5d1_3d_2darray_view_layer(&ctx);
    test_k4b5d2_clear_att_multilayer(&ctx);
    test_k4b5e_blit_3d_linear(&ctx);
    test_k4b5f_msaa_midpass_barrier(&ctx);
    test_k4b5g_dyn_rendering_locs(&ctx);
    test_k4b5h_dyn_raster_discard_enable(&ctx);
    test_k4b6_push_desc_whole_size_and_sampler(&ctx);
    test_k4b6_resolve_image2_multi_region(&ctx);
    test_k4b7_sample_locations_safety(&ctx);
    test_k4b7_int_msaa_resolve(&ctx);
    k4_destroy_ctx(&ctx);
    if (vk_icd_nibbler_gate_verify_and_clean(nib_dir, "BS_VK_ICD_K4_GPU") != 0) g_fails++;
    printf("BS_VK_ICD_K4_GPU: fails=%d\n", g_fails);
    return g_fails ? 1 : 0;
}
