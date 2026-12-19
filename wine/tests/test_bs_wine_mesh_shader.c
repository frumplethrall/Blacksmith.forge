/*
 * Blacksmith/wine/tests/test_bs_wine_mesh_shader.c
 * Automated x86_64 Windows PE Vulkan 1.3 VK_EXT_mesh_shader E2E GPU test (MTL_DEBUG_LAYER=1).
 *
 * Verifies:
 *   1. VK_EXT_mesh_shader advertised in vkEnumerateDeviceExtensionProperties.
 *   2. VkPhysicalDeviceMeshShaderFeaturesEXT (taskShader=1, meshShader=1) and
 *      VkPhysicalDeviceMeshShaderPropertiesEXT (Apple10 Metal 4 limits) populated via pNext.
 *   3. vkGetDeviceProcAddr resolves vkCmdDrawMeshTasksEXT, vkCmdDrawMeshTasksIndirectEXT,
 *      and vkCmdDrawMeshTasksIndirectCountEXT.
 *   4. Pass 1: vkCmdDrawMeshTasksEXT (TaskEXT + MeshEXT + FS with taskPayloadSharedEXT) -> Green (0,255,0,255).
 *   5. Pass 2: vkCmdDrawMeshTasksIndirectEXT (Mesh-only + FS) -> Blue (0,0,255,255).
 *   6. Pass 3: vkCmdDrawMeshTasksIndirectCountEXT (count=1, max=2, slot0={0,0,0}, slot1={1,1,1}) -> Red clear preserved (255,0,0,255).
 *   7. Pass 4: vkCmdDrawMeshTasksIndirectCountEXT (count=2, max=2, slot0={0,0,0}, slot1={1,1,1}) -> Blue (0,0,255,255).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "bs_bellows_mem_ops.h"
#include <string.h>

#define IMG_W 64u
#define IMG_H 64u

static const uint32_t kSpvTask[] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x00000022u, 0x00000000u, 0x00020011u, 0x000014a3u, 0x0006000au,
    0x5f565053u, 0x5f545845u, 0x6873656du, 0x6168735fu, 0x00726564u, 0x0006000bu, 0x00000001u, 0x4c534c47u,
    0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0007000fu, 0x000014f4u,
    0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000bu, 0x00000018u, 0x0006014bu, 0x00000004u, 0x00000026u,
    0x00000007u, 0x00000008u, 0x00000008u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x00060004u, 0x455f4c47u,
    0x6d5f5458u, 0x5f687365u, 0x64616873u, 0x00007265u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u,
    0x00080005u, 0x0000000bu, 0x4c5f6c67u, 0x6c61636fu, 0x6f766e49u, 0x69746163u, 0x44496e6fu, 0x00000000u,
    0x00040005u, 0x00000016u, 0x6c796150u, 0x0064616fu, 0x00050006u, 0x00000016u, 0x00000000u, 0x6f6c6f63u,
    0x00000072u, 0x00030005u, 0x00000018u, 0x00000070u, 0x00040047u, 0x0000000bu, 0x0000000bu, 0x0000001bu,
    0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u,
    0x00000000u, 0x0004002bu, 0x00000006u, 0x00000007u, 0x00000020u, 0x0004002bu, 0x00000006u, 0x00000008u,
    0x00000001u, 0x00040017u, 0x00000009u, 0x00000006u, 0x00000003u, 0x00040020u, 0x0000000au, 0x00000001u,
    0x00000009u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000000cu,
    0x00000000u, 0x00040020u, 0x0000000du, 0x00000001u, 0x00000006u, 0x00020014u, 0x00000010u, 0x00030016u,
    0x00000014u, 0x00000020u, 0x00040017u, 0x00000015u, 0x00000014u, 0x00000004u, 0x0003001eu, 0x00000016u,
    0x00000015u, 0x00040020u, 0x00000017u, 0x0000151au, 0x00000016u, 0x0004003bu, 0x00000017u, 0x00000018u,
    0x0000151au, 0x00040015u, 0x00000019u, 0x00000020u, 0x00000001u, 0x0004002bu, 0x00000019u, 0x0000001au,
    0x00000000u, 0x0004002bu, 0x00000014u, 0x0000001bu, 0x00000000u, 0x0004002bu, 0x00000014u, 0x0000001cu,
    0x3f800000u, 0x0007002cu, 0x00000015u, 0x0000001du, 0x0000001bu, 0x0000001cu, 0x0000001bu, 0x0000001cu,
    0x00040020u, 0x0000001eu, 0x0000151au, 0x00000015u, 0x0006002cu, 0x00000009u, 0x00000021u, 0x00000007u,
    0x00000008u, 0x00000008u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u,
    0x00000005u, 0x00050041u, 0x0000000du, 0x0000000eu, 0x0000000bu, 0x0000000cu, 0x0004003du, 0x00000006u,
    0x0000000fu, 0x0000000eu, 0x000500aau, 0x00000010u, 0x00000011u, 0x0000000fu, 0x0000000cu, 0x000300f7u,
    0x00000013u, 0x00000000u, 0x000400fau, 0x00000011u, 0x00000012u, 0x00000013u, 0x000200f8u, 0x00000012u,
    0x00050041u, 0x0000001eu, 0x0000001fu, 0x00000018u, 0x0000001au, 0x0003003eu, 0x0000001fu, 0x0000001du,
    0x000200f9u, 0x00000013u, 0x000200f8u, 0x00000013u, 0x000514aeu, 0x00000008u, 0x00000008u, 0x00000008u,
    0x00000018u, 0x00010038u,
};

static const uint32_t kSpvMeshPayload[] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x00000049u, 0x00000000u, 0x00020011u, 0x000014a3u, 0x0006000au,
    0x5f565053u, 0x5f545845u, 0x6873656du, 0x6168735fu, 0x00726564u, 0x0006000bu, 0x00000001u, 0x4c534c47u,
    0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x000a000fu, 0x000014f5u,
    0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000du, 0x00000018u, 0x00000033u, 0x00000037u, 0x00000043u,
    0x0006014bu, 0x00000004u, 0x00000026u, 0x00000007u, 0x00000008u, 0x00000008u, 0x00040010u, 0x00000004u,
    0x0000001au, 0x00000003u, 0x00040010u, 0x00000004u, 0x00001496u, 0x00000001u, 0x00030010u, 0x00000004u,
    0x000014b2u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x00060004u, 0x455f4c47u, 0x6d5f5458u, 0x5f687365u,
    0x64616873u, 0x00007265u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00030005u, 0x0000000au,
    0x00006469u, 0x00080005u, 0x0000000du, 0x4c5f6c67u, 0x6c61636fu, 0x6f766e49u, 0x69746163u, 0x44496e6fu,
    0x00000000u, 0x00070005u, 0x00000015u, 0x4d5f6c67u, 0x50687365u, 0x65567265u, 0x78657472u, 0x00545845u,
    0x00060006u, 0x00000015u, 0x00000000u, 0x505f6c67u, 0x7469736fu, 0x006e6f69u, 0x00070006u, 0x00000015u,
    0x00000001u, 0x505f6c67u, 0x746e696fu, 0x657a6953u, 0x00000000u, 0x00070006u, 0x00000015u, 0x00000002u,
    0x435f6c67u, 0x4470696cu, 0x61747369u, 0x0065636eu, 0x00070006u, 0x00000015u, 0x00000003u, 0x435f6c67u,
    0x446c6c75u, 0x61747369u, 0x0065636eu, 0x00070005u, 0x00000018u, 0x4d5f6c67u, 0x56687365u, 0x69747265u,
    0x45736563u, 0x00005458u, 0x00050005u, 0x00000026u, 0x65646e69u, 0x6c626178u, 0x00000065u, 0x00050005u,
    0x00000033u, 0x4374756fu, 0x726f6c6fu, 0x00000000u, 0x00040005u, 0x00000035u, 0x6c796150u, 0x0064616fu,
    0x00050006u, 0x00000035u, 0x00000000u, 0x6f6c6f63u, 0x00000072u, 0x00030005u, 0x00000037u, 0x00000070u,
    0x000a0005u, 0x00000043u, 0x505f6c67u, 0x696d6972u, 0x65766974u, 0x61697254u, 0x656c676eu, 0x69646e49u,
    0x45736563u, 0x00005458u, 0x00040047u, 0x0000000du, 0x0000000bu, 0x0000001bu, 0x00030047u, 0x00000015u,
    0x00000002u, 0x00050048u, 0x00000015u, 0x00000000u, 0x0000000bu, 0x00000000u, 0x00050048u, 0x00000015u,
    0x00000001u, 0x0000000bu, 0x00000001u, 0x00050048u, 0x00000015u, 0x00000002u, 0x0000000bu, 0x00000003u,
    0x00050048u, 0x00000015u, 0x00000003u, 0x0000000bu, 0x00000004u, 0x00030047u, 0x00000026u, 0x00000018u,
    0x00040047u, 0x00000033u, 0x0000001eu, 0x00000000u, 0x00040047u, 0x00000043u, 0x0000000bu, 0x000014b0u,
    0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u, 0x00000020u,
    0x00000000u, 0x0004002bu, 0x00000006u, 0x00000007u, 0x00000003u, 0x0004002bu, 0x00000006u, 0x00000008u,
    0x00000001u, 0x00040020u, 0x00000009u, 0x00000007u, 0x00000006u, 0x00040017u, 0x0000000bu, 0x00000006u,
    0x00000003u, 0x00040020u, 0x0000000cu, 0x00000001u, 0x0000000bu, 0x0004003bu, 0x0000000cu, 0x0000000du,
    0x00000001u, 0x0004002bu, 0x00000006u, 0x0000000eu, 0x00000000u, 0x00040020u, 0x0000000fu, 0x00000001u,
    0x00000006u, 0x00030016u, 0x00000012u, 0x00000020u, 0x00040017u, 0x00000013u, 0x00000012u, 0x00000004u,
    0x0004001cu, 0x00000014u, 0x00000012u, 0x00000008u, 0x0006001eu, 0x00000015u, 0x00000013u, 0x00000012u,
    0x00000014u, 0x00000014u, 0x0004001cu, 0x00000016u, 0x00000015u, 0x00000007u, 0x00040020u, 0x00000017u,
    0x00000003u, 0x00000016u, 0x0004003bu, 0x00000017u, 0x00000018u, 0x00000003u, 0x00040015u, 0x0000001au,
    0x00000020u, 0x00000001u, 0x0004002bu, 0x0000001au, 0x0000001bu, 0x00000000u, 0x00040017u, 0x0000001cu,
    0x00000012u, 0x00000002u, 0x0004001cu, 0x0000001du, 0x0000001cu, 0x00000007u, 0x0004002bu, 0x00000012u,
    0x0000001eu, 0xbf800000u, 0x0005002cu, 0x0000001cu, 0x0000001fu, 0x0000001eu, 0x0000001eu, 0x0004002bu,
    0x00000012u, 0x00000020u, 0x40400000u, 0x0005002cu, 0x0000001cu, 0x00000021u, 0x00000020u, 0x0000001eu,
    0x0005002cu, 0x0000001cu, 0x00000022u, 0x0000001eu, 0x00000020u, 0x0006002cu, 0x0000001du, 0x00000023u,
    0x0000001fu, 0x00000021u, 0x00000022u, 0x00040020u, 0x00000025u, 0x00000007u, 0x0000001du, 0x00040020u,
    0x00000027u, 0x00000007u, 0x0000001cu, 0x0004002bu, 0x00000012u, 0x0000002au, 0x00000000u, 0x0004002bu,
    0x00000012u, 0x0000002bu, 0x3f800000u, 0x00040020u, 0x0000002fu, 0x00000003u, 0x00000013u, 0x0004001cu,
    0x00000031u, 0x00000013u, 0x00000007u, 0x00040020u, 0x00000032u, 0x00000003u, 0x00000031u, 0x0004003bu,
    0x00000032u, 0x00000033u, 0x00000003u, 0x0003001eu, 0x00000035u, 0x00000013u, 0x00040020u, 0x00000036u,
    0x0000151au, 0x00000035u, 0x0004003bu, 0x00000036u, 0x00000037u, 0x0000151au, 0x00040020u, 0x00000038u,
    0x0000151au, 0x00000013u, 0x00020014u, 0x0000003du, 0x0004001cu, 0x00000041u, 0x0000000bu, 0x00000008u,
    0x00040020u, 0x00000042u, 0x00000003u, 0x00000041u, 0x0004003bu, 0x00000042u, 0x00000043u, 0x00000003u,
    0x0004002bu, 0x00000006u, 0x00000044u, 0x00000002u, 0x0006002cu, 0x0000000bu, 0x00000045u, 0x0000000eu,
    0x00000008u, 0x00000044u, 0x00040020u, 0x00000046u, 0x00000003u, 0x0000000bu, 0x0006002cu, 0x0000000bu,
    0x00000048u, 0x00000007u, 0x00000008u, 0x00000008u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u,
    0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x00000009u, 0x0000000au, 0x00000007u, 0x0005003bu,
    0x00000025u, 0x00000026u, 0x00000007u, 0x00000023u, 0x000314afu, 0x00000007u, 0x00000008u, 0x00050041u,
    0x0000000fu, 0x00000010u, 0x0000000du, 0x0000000eu, 0x0004003du, 0x00000006u, 0x00000011u, 0x00000010u,
    0x0003003eu, 0x0000000au, 0x00000011u, 0x0004003du, 0x00000006u, 0x00000019u, 0x0000000au, 0x0004003du,
    0x00000006u, 0x00000024u, 0x0000000au, 0x00050041u, 0x00000027u, 0x00000028u, 0x00000026u, 0x00000024u,
    0x0004003du, 0x0000001cu, 0x00000029u, 0x00000028u, 0x00050051u, 0x00000012u, 0x0000002cu, 0x00000029u,
    0x00000000u, 0x00050051u, 0x00000012u, 0x0000002du, 0x00000029u, 0x00000001u, 0x00070050u, 0x00000013u,
    0x0000002eu, 0x0000002cu, 0x0000002du, 0x0000002au, 0x0000002bu, 0x00060041u, 0x0000002fu, 0x00000030u,
    0x00000018u, 0x00000019u, 0x0000001bu, 0x0003003eu, 0x00000030u, 0x0000002eu, 0x0004003du, 0x00000006u,
    0x00000034u, 0x0000000au, 0x00050041u, 0x00000038u, 0x00000039u, 0x00000037u, 0x0000001bu, 0x0004003du,
    0x00000013u, 0x0000003au, 0x00000039u, 0x00050041u, 0x0000002fu, 0x0000003bu, 0x00000033u, 0x00000034u,
    0x0003003eu, 0x0000003bu, 0x0000003au, 0x0004003du, 0x00000006u, 0x0000003cu, 0x0000000au, 0x000500aau,
    0x0000003du, 0x0000003eu, 0x0000003cu, 0x0000000eu, 0x000300f7u, 0x00000040u, 0x00000000u, 0x000400fau,
    0x0000003eu, 0x0000003fu, 0x00000040u, 0x000200f8u, 0x0000003fu, 0x00050041u, 0x00000046u, 0x00000047u,
    0x00000043u, 0x0000001bu, 0x0003003eu, 0x00000047u, 0x00000045u, 0x000200f9u, 0x00000040u, 0x000200f8u,
    0x00000040u, 0x000100fdu, 0x00010038u,
};

static const uint32_t kSpvMeshOnly[] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x00000044u, 0x00000000u, 0x00020011u, 0x000014a3u, 0x0006000au,
    0x5f565053u, 0x5f545845u, 0x6873656du, 0x6168735fu, 0x00726564u, 0x0006000bu, 0x00000001u, 0x4c534c47u,
    0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0009000fu, 0x000014f5u,
    0x00000004u, 0x6e69616du, 0x00000000u, 0x0000000du, 0x00000018u, 0x00000033u, 0x0000003eu, 0x0006014bu,
    0x00000004u, 0x00000026u, 0x00000007u, 0x00000008u, 0x00000008u, 0x00040010u, 0x00000004u, 0x0000001au,
    0x00000003u, 0x00040010u, 0x00000004u, 0x00001496u, 0x00000001u, 0x00030010u, 0x00000004u, 0x000014b2u,
    0x00030003u, 0x00000002u, 0x000001c2u, 0x00060004u, 0x455f4c47u, 0x6d5f5458u, 0x5f687365u, 0x64616873u,
    0x00007265u, 0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00030005u, 0x0000000au, 0x00006469u,
    0x00080005u, 0x0000000du, 0x4c5f6c67u, 0x6c61636fu, 0x6f766e49u, 0x69746163u, 0x44496e6fu, 0x00000000u,
    0x00070005u, 0x00000015u, 0x4d5f6c67u, 0x50687365u, 0x65567265u, 0x78657472u, 0x00545845u, 0x00060006u,
    0x00000015u, 0x00000000u, 0x505f6c67u, 0x7469736fu, 0x006e6f69u, 0x00070006u, 0x00000015u, 0x00000001u,
    0x505f6c67u, 0x746e696fu, 0x657a6953u, 0x00000000u, 0x00070006u, 0x00000015u, 0x00000002u, 0x435f6c67u,
    0x4470696cu, 0x61747369u, 0x0065636eu, 0x00070006u, 0x00000015u, 0x00000003u, 0x435f6c67u, 0x446c6c75u,
    0x61747369u, 0x0065636eu, 0x00070005u, 0x00000018u, 0x4d5f6c67u, 0x56687365u, 0x69747265u, 0x45736563u,
    0x00005458u, 0x00050005u, 0x00000026u, 0x65646e69u, 0x6c626178u, 0x00000065u, 0x00050005u, 0x00000033u,
    0x4374756fu, 0x726f6c6fu, 0x00000000u, 0x000a0005u, 0x0000003eu, 0x505f6c67u, 0x696d6972u, 0x65766974u,
    0x61697254u, 0x656c676eu, 0x69646e49u, 0x45736563u, 0x00005458u, 0x00040047u, 0x0000000du, 0x0000000bu,
    0x0000001bu, 0x00030047u, 0x00000015u, 0x00000002u, 0x00050048u, 0x00000015u, 0x00000000u, 0x0000000bu,
    0x00000000u, 0x00050048u, 0x00000015u, 0x00000001u, 0x0000000bu, 0x00000001u, 0x00050048u, 0x00000015u,
    0x00000002u, 0x0000000bu, 0x00000003u, 0x00050048u, 0x00000015u, 0x00000003u, 0x0000000bu, 0x00000004u,
    0x00030047u, 0x00000026u, 0x00000018u, 0x00040047u, 0x00000033u, 0x0000001eu, 0x00000000u, 0x00040047u,
    0x0000003eu, 0x0000000bu, 0x000014b0u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u,
    0x00040015u, 0x00000006u, 0x00000020u, 0x00000000u, 0x0004002bu, 0x00000006u, 0x00000007u, 0x00000003u,
    0x0004002bu, 0x00000006u, 0x00000008u, 0x00000001u, 0x00040020u, 0x00000009u, 0x00000007u, 0x00000006u,
    0x00040017u, 0x0000000bu, 0x00000006u, 0x00000003u, 0x00040020u, 0x0000000cu, 0x00000001u, 0x0000000bu,
    0x0004003bu, 0x0000000cu, 0x0000000du, 0x00000001u, 0x0004002bu, 0x00000006u, 0x0000000eu, 0x00000000u,
    0x00040020u, 0x0000000fu, 0x00000001u, 0x00000006u, 0x00030016u, 0x00000012u, 0x00000020u, 0x00040017u,
    0x00000013u, 0x00000012u, 0x00000004u, 0x0004001cu, 0x00000014u, 0x00000012u, 0x00000008u, 0x0006001eu,
    0x00000015u, 0x00000013u, 0x00000012u, 0x00000014u, 0x00000014u, 0x0004001cu, 0x00000016u, 0x00000015u,
    0x00000007u, 0x00040020u, 0x00000017u, 0x00000003u, 0x00000016u, 0x0004003bu, 0x00000017u, 0x00000018u,
    0x00000003u, 0x00040015u, 0x0000001au, 0x00000020u, 0x00000001u, 0x0004002bu, 0x0000001au, 0x0000001bu,
    0x00000000u, 0x00040017u, 0x0000001cu, 0x00000012u, 0x00000002u, 0x0004001cu, 0x0000001du, 0x0000001cu,
    0x00000007u, 0x0004002bu, 0x00000012u, 0x0000001eu, 0xbf800000u, 0x0005002cu, 0x0000001cu, 0x0000001fu,
    0x0000001eu, 0x0000001eu, 0x0004002bu, 0x00000012u, 0x00000020u, 0x40400000u, 0x0005002cu, 0x0000001cu,
    0x00000021u, 0x00000020u, 0x0000001eu, 0x0005002cu, 0x0000001cu, 0x00000022u, 0x0000001eu, 0x00000020u,
    0x0006002cu, 0x0000001du, 0x00000023u, 0x0000001fu, 0x00000021u, 0x00000022u, 0x00040020u, 0x00000025u,
    0x00000007u, 0x0000001du, 0x00040020u, 0x00000027u, 0x00000007u, 0x0000001cu, 0x0004002bu, 0x00000012u,
    0x0000002au, 0x00000000u, 0x0004002bu, 0x00000012u, 0x0000002bu, 0x3f800000u, 0x00040020u, 0x0000002fu,
    0x00000003u, 0x00000013u, 0x0004001cu, 0x00000031u, 0x00000013u, 0x00000007u, 0x00040020u, 0x00000032u,
    0x00000003u, 0x00000031u, 0x0004003bu, 0x00000032u, 0x00000033u, 0x00000003u, 0x0007002cu, 0x00000013u,
    0x00000035u, 0x0000002au, 0x0000002au, 0x0000002bu, 0x0000002bu, 0x00020014u, 0x00000038u, 0x0004001cu,
    0x0000003cu, 0x0000000bu, 0x00000008u, 0x00040020u, 0x0000003du, 0x00000003u, 0x0000003cu, 0x0004003bu,
    0x0000003du, 0x0000003eu, 0x00000003u, 0x0004002bu, 0x00000006u, 0x0000003fu, 0x00000002u, 0x0006002cu,
    0x0000000bu, 0x00000040u, 0x0000000eu, 0x00000008u, 0x0000003fu, 0x00040020u, 0x00000041u, 0x00000003u,
    0x0000000bu, 0x0006002cu, 0x0000000bu, 0x00000043u, 0x00000007u, 0x00000008u, 0x00000008u, 0x00050036u,
    0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x00000009u,
    0x0000000au, 0x00000007u, 0x0005003bu, 0x00000025u, 0x00000026u, 0x00000007u, 0x00000023u, 0x000314afu,
    0x00000007u, 0x00000008u, 0x00050041u, 0x0000000fu, 0x00000010u, 0x0000000du, 0x0000000eu, 0x0004003du,
    0x00000006u, 0x00000011u, 0x00000010u, 0x0003003eu, 0x0000000au, 0x00000011u, 0x0004003du, 0x00000006u,
    0x00000019u, 0x0000000au, 0x0004003du, 0x00000006u, 0x00000024u, 0x0000000au, 0x00050041u, 0x00000027u,
    0x00000028u, 0x00000026u, 0x00000024u, 0x0004003du, 0x0000001cu, 0x00000029u, 0x00000028u, 0x00050051u,
    0x00000012u, 0x0000002cu, 0x00000029u, 0x00000000u, 0x00050051u, 0x00000012u, 0x0000002du, 0x00000029u,
    0x00000001u, 0x00070050u, 0x00000013u, 0x0000002eu, 0x0000002cu, 0x0000002du, 0x0000002au, 0x0000002bu,
    0x00060041u, 0x0000002fu, 0x00000030u, 0x00000018u, 0x00000019u, 0x0000001bu, 0x0003003eu, 0x00000030u,
    0x0000002eu, 0x0004003du, 0x00000006u, 0x00000034u, 0x0000000au, 0x00050041u, 0x0000002fu, 0x00000036u,
    0x00000033u, 0x00000034u, 0x0003003eu, 0x00000036u, 0x00000035u, 0x0004003du, 0x00000006u, 0x00000037u,
    0x0000000au, 0x000500aau, 0x00000038u, 0x00000039u, 0x00000037u, 0x0000000eu, 0x000300f7u, 0x0000003bu,
    0x00000000u, 0x000400fau, 0x00000039u, 0x0000003au, 0x0000003bu, 0x000200f8u, 0x0000003au, 0x00050041u,
    0x00000041u, 0x00000042u, 0x0000003eu, 0x0000001bu, 0x0003003eu, 0x00000042u, 0x00000040u, 0x000200f9u,
    0x0000003bu, 0x000200f8u, 0x0000003bu, 0x000100fdu, 0x00010038u,
};

static const uint32_t kSpvFrag[] = {
    0x07230203u, 0x00010600u, 0x0008000bu, 0x0000000du, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000bu,
    0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u,
    0x0007000fu, 0x00000004u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00000009u, 0x0000000bu, 0x00030010u,
    0x00000004u, 0x00000007u, 0x00030003u, 0x00000002u, 0x000001c2u, 0x00040005u, 0x00000004u, 0x6e69616du,
    0x00000000u, 0x00050005u, 0x00000009u, 0x67617266u, 0x6f6c6f43u, 0x00000072u, 0x00040005u, 0x0000000bu,
    0x6f436e69u, 0x00726f6cu, 0x00040047u, 0x00000009u, 0x0000001eu, 0x00000000u, 0x00040047u, 0x0000000bu,
    0x0000001eu, 0x00000000u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u,
    0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u,
    0x00000003u, 0x00000007u, 0x0004003bu, 0x00000008u, 0x00000009u, 0x00000003u, 0x00040020u, 0x0000000au,
    0x00000001u, 0x00000007u, 0x0004003bu, 0x0000000au, 0x0000000bu, 0x00000001u, 0x00050036u, 0x00000002u,
    0x00000004u, 0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003du, 0x00000007u, 0x0000000cu,
    0x0000000bu, 0x0003003eu, 0x00000009u, 0x0000000cu, 0x000100fdu, 0x00010038u,
};

static uint32_t find_mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if ((bits & (1u << i)) && ((mp->memoryTypes[i].propertyFlags & want) == want)) return i;
    }
    for (uint32_t i = 0u; i < mp->memoryTypeCount; i++) {
        if (bits & (1u << i)) return i;
    }
    return 0u;
}

int main(void) {
    HMODULE mod = LoadLibraryA("vulkan-1.dll");
    if (!mod) { fprintf(stderr, "FAIL: LoadLibraryA(vulkan-1.dll)\n"); return 1; }
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(mod, "vkGetInstanceProcAddr");
    PFN_vkGetDeviceProcAddr   gdpa = (PFN_vkGetDeviceProcAddr)(void *)GetProcAddress(mod, "vkGetDeviceProcAddr");
    if (!gipa || !gdpa) { fprintf(stderr, "FAIL: missing vkGet*ProcAddr\n"); return 1; }

    PFN_vkCreateInstance p_vkCreateInstance = (PFN_vkCreateInstance)(void *)gipa(NULL, "vkCreateInstance");
    if (!p_vkCreateInstance) { fprintf(stderr, "FAIL: missing vkCreateInstance\n"); return 2; }

    VkApplicationInfo ai;
    bs_mem_zero(NULL, &ai, sizeof(ai));
    ai.sType      = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici;
    bs_mem_zero(NULL, &ici, sizeof(ici));
    ici.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;
    VkInstance inst = VK_NULL_HANDLE;
    if (p_vkCreateInstance(&ici, NULL, &inst) != VK_SUCCESS) { fprintf(stderr, "FAIL: vkCreateInstance\n"); return 3; }

#define LOAD_I(fn) PFN_##fn p_##fn = (PFN_##fn)(void *)gipa(inst, #fn); if (!p_##fn) { fprintf(stderr, "FAIL: missing %s\n", #fn); return 2; }
    LOAD_I(vkDestroyInstance);
    LOAD_I(vkEnumeratePhysicalDevices);
    LOAD_I(vkEnumerateDeviceExtensionProperties);
    LOAD_I(vkGetPhysicalDeviceFeatures2);
    LOAD_I(vkGetPhysicalDeviceProperties2);
    LOAD_I(vkGetPhysicalDeviceMemoryProperties);
    LOAD_I(vkCreateDevice);
    LOAD_I(vkDestroyDevice);
    LOAD_I(vkGetDeviceQueue);
    LOAD_I(vkCreateShaderModule);
    LOAD_I(vkDestroyShaderModule);
    LOAD_I(vkCreatePipelineLayout);
    LOAD_I(vkDestroyPipelineLayout);
    LOAD_I(vkCreateGraphicsPipelines);
    LOAD_I(vkDestroyPipeline);
    LOAD_I(vkCreateImage);
    LOAD_I(vkDestroyImage);
    LOAD_I(vkGetImageMemoryRequirements);
    LOAD_I(vkBindImageMemory);
    LOAD_I(vkCreateImageView);
    LOAD_I(vkDestroyImageView);
    LOAD_I(vkCreateBuffer);
    LOAD_I(vkDestroyBuffer);
    LOAD_I(vkGetBufferMemoryRequirements);
    LOAD_I(vkBindBufferMemory);
    LOAD_I(vkAllocateMemory);
    LOAD_I(vkFreeMemory);
    LOAD_I(vkMapMemory);
    LOAD_I(vkUnmapMemory);
    LOAD_I(vkCreateCommandPool);
    LOAD_I(vkDestroyCommandPool);
    LOAD_I(vkAllocateCommandBuffers);
    LOAD_I(vkResetCommandBuffer);
    LOAD_I(vkBeginCommandBuffer);
    LOAD_I(vkEndCommandBuffer);
    LOAD_I(vkCmdBeginRendering);
    LOAD_I(vkCmdEndRendering);
    LOAD_I(vkCmdBindPipeline);
    LOAD_I(vkCmdSetViewport);
    LOAD_I(vkCmdSetScissor);
    LOAD_I(vkCmdCopyImageToBuffer);
    LOAD_I(vkCreateFence);
    LOAD_I(vkDestroyFence);
    LOAD_I(vkWaitForFences);
    LOAD_I(vkResetFences);
    LOAD_I(vkQueueSubmit);
#undef LOAD_I

    uint32_t pcnt = 1u;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    if (p_vkEnumeratePhysicalDevices(inst, &pcnt, &pd) != VK_SUCCESS || pcnt == 0u) {
        fprintf(stderr, "FAIL: vkEnumeratePhysicalDevices\n");
        return 4;
    }

    /* 1. Check VK_EXT_mesh_shader extension advertisement */
    uint32_t ecnt = 0u;
    p_vkEnumerateDeviceExtensionProperties(pd, NULL, &ecnt, NULL);
    VkExtensionProperties *exts = (VkExtensionProperties *)bs_mem_host_calloc(NULL, ecnt ? ecnt : 1u, sizeof(*exts));
    p_vkEnumerateDeviceExtensionProperties(pd, NULL, &ecnt, exts);
    int has_mesh_ext = 0;
    for (uint32_t i = 0u; i < ecnt; i++) {
        if (strcmp(exts[i].extensionName, VK_EXT_MESH_SHADER_EXTENSION_NAME) == 0) {
            has_mesh_ext = 1;
            break;
        }
    }
    bs_mem_host_free(NULL, exts);
    if (!has_mesh_ext) {
        fprintf(stderr, "FAIL: VK_EXT_mesh_shader NOT advertised (ext_count=%u)\n", ecnt);
        return 10;
    }

    /* 2. Check VkPhysicalDeviceMeshShaderFeaturesEXT + PropertiesEXT */
    VkPhysicalDeviceMeshShaderFeaturesEXT mfeat;
    bs_mem_zero(NULL, &mfeat, sizeof(mfeat));
    mfeat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
    VkPhysicalDeviceFeatures2 f2;
    bs_mem_zero(NULL, &f2, sizeof(f2));
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &mfeat;
    p_vkGetPhysicalDeviceFeatures2(pd, &f2);
    if (!mfeat.taskShader || !mfeat.meshShader) {
        fprintf(stderr, "FAIL: MeshShaderFeaturesEXT task=%u mesh=%u\n", mfeat.taskShader, mfeat.meshShader);
        return 11;
    }

    VkPhysicalDeviceMeshShaderPropertiesEXT mprop;
    bs_mem_zero(NULL, &mprop, sizeof(mprop));
    mprop.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 p2;
    bs_mem_zero(NULL, &p2, sizeof(p2));
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &mprop;
    p_vkGetPhysicalDeviceProperties2(pd, &p2);
    if (mprop.maxTaskWorkGroupInvocations < 128u || mprop.maxMeshWorkGroupInvocations < 128u ||
        mprop.maxTaskPayloadSize < 16384u || mprop.maxMeshOutputVertices < 256u ||
        mprop.maxMeshOutputPrimitives < 256u || mprop.maxPreferredTaskWorkGroupInvocations != 32u ||
        mprop.maxPreferredMeshWorkGroupInvocations != 32u) {
        fprintf(stderr, "FAIL: MeshShaderPropertiesEXT bad limits (taskInv=%u meshInv=%u pay=%u vtx=%u prim=%u pref=%u/%u)\n",
                mprop.maxTaskWorkGroupInvocations, mprop.maxMeshWorkGroupInvocations,
                mprop.maxTaskPayloadSize, mprop.maxMeshOutputVertices, mprop.maxMeshOutputPrimitives,
                mprop.maxPreferredTaskWorkGroupInvocations, mprop.maxPreferredMeshWorkGroupInvocations);
        return 12;
    }

    /* 3. Create logical device with VK_EXT_mesh_shader & dynamicRendering */
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    bs_mem_zero(NULL, &qci, sizeof(qci));
    qci.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueCount       = 1u;
    qci.pQueuePriorities = &qprio;

    VkPhysicalDeviceDynamicRenderingFeatures drf;
    bs_mem_zero(NULL, &drf, sizeof(drf));
    drf.sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
    drf.dynamicRendering = VK_TRUE;
    drf.pNext            = &mfeat;

    const char *en_exts[1] = { VK_EXT_MESH_SHADER_EXTENSION_NAME };
    VkDeviceCreateInfo dci;
    bs_mem_zero(NULL, &dci, sizeof(dci));
    dci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext                   = &drf;
    dci.queueCreateInfoCount    = 1u;
    dci.pQueueCreateInfos       = &qci;
    dci.enabledExtensionCount   = 1u;
    dci.ppEnabledExtensionNames = en_exts;
    VkDevice dev = VK_NULL_HANDLE;
    if (p_vkCreateDevice(pd, &dci, NULL, &dev) != VK_SUCCESS) { fprintf(stderr, "FAIL: vkCreateDevice\n"); return 13; }

    PFN_vkCmdDrawMeshTasksEXT p_vkCmdDrawMeshTasksEXT =
        (PFN_vkCmdDrawMeshTasksEXT)(void *)gdpa(dev, "vkCmdDrawMeshTasksEXT");
    PFN_vkCmdDrawMeshTasksIndirectEXT p_vkCmdDrawMeshTasksIndirectEXT =
        (PFN_vkCmdDrawMeshTasksIndirectEXT)(void *)gdpa(dev, "vkCmdDrawMeshTasksIndirectEXT");
    PFN_vkCmdDrawMeshTasksIndirectCountEXT p_vkCmdDrawMeshTasksIndirectCountEXT =
        (PFN_vkCmdDrawMeshTasksIndirectCountEXT)(void *)gdpa(dev, "vkCmdDrawMeshTasksIndirectCountEXT");
    if (!p_vkCmdDrawMeshTasksEXT || !p_vkCmdDrawMeshTasksIndirectEXT || !p_vkCmdDrawMeshTasksIndirectCountEXT) {
        fprintf(stderr, "FAIL: vkGetDeviceProcAddr missing DrawMeshTasks*EXT (%p/%p/%p)\n",
                (void *)p_vkCmdDrawMeshTasksEXT, (void *)p_vkCmdDrawMeshTasksIndirectEXT,
                (void *)p_vkCmdDrawMeshTasksIndirectCountEXT);
        return 14;
    }

    VkQueue q = VK_NULL_HANDLE;
    p_vkGetDeviceQueue(dev, 0u, 0u, &q);

    VkPhysicalDeviceMemoryProperties mp;
    p_vkGetPhysicalDeviceMemoryProperties(pd, &mp);

    /* Create shader modules */
    VkShaderModule sm_task = VK_NULL_HANDLE, sm_mesh_pay = VK_NULL_HANDLE;
    VkShaderModule sm_mesh_only = VK_NULL_HANDLE, sm_frag = VK_NULL_HANDLE;
    struct { const uint32_t *w; size_t sz; VkShaderModule *out; } mods[4] = {
        { kSpvTask,        sizeof(kSpvTask),        &sm_task },
        { kSpvMeshPayload, sizeof(kSpvMeshPayload), &sm_mesh_pay },
        { kSpvMeshOnly,    sizeof(kSpvMeshOnly),    &sm_mesh_only },
        { kSpvFrag,        sizeof(kSpvFrag),        &sm_frag },
    };
    for (int i = 0; i < 4; i++) {
        VkShaderModuleCreateInfo smci;
        bs_mem_zero(NULL, &smci, sizeof(smci));
        smci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = mods[i].sz;
        smci.pCode    = mods[i].w;
        if (p_vkCreateShaderModule(dev, &smci, NULL, mods[i].out) != VK_SUCCESS) {
            fprintf(stderr, "FAIL: vkCreateShaderModule[%d]\n", i);
            return 15;
        }
    }

    VkPipelineLayoutCreateInfo plci;
    bs_mem_zero(NULL, &plci, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    VkPipelineLayout pl = VK_NULL_HANDLE;
    if (p_vkCreatePipelineLayout(dev, &plci, NULL, &pl) != VK_SUCCESS) { fprintf(stderr, "FAIL: pl\n"); return 16; }

    /* Create Pipeline 0 (TaskEXT + MeshEXT + FS) and Pipeline 1 (MeshOnly + FS) */
    VkFormat color_fmt = VK_FORMAT_B8G8R8A8_UNORM;
    VkPipelineRenderingCreateInfo prci;
    bs_mem_zero(NULL, &prci, sizeof(prci));
    prci.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    prci.colorAttachmentCount    = 1u;
    prci.pColorAttachmentFormats = &color_fmt;

    VkPipelineViewportStateCreateInfo vsci;
    bs_mem_zero(NULL, &vsci, sizeof(vsci));
    vsci.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vsci.viewportCount = 1u;
    vsci.scissorCount  = 1u;

    VkPipelineRasterizationStateCreateInfo rsci;
    bs_mem_zero(NULL, &rsci, sizeof(rsci));
    rsci.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rsci.polygonMode = VK_POLYGON_MODE_FILL;
    rsci.cullMode    = VK_CULL_MODE_NONE;
    rsci.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rsci.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo msci;
    bs_mem_zero(NULL, &msci, sizeof(msci));
    msci.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    msci.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cba;
    bs_mem_zero(NULL, &cba, sizeof(cba));
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cbsci;
    bs_mem_zero(NULL, &cbsci, sizeof(cbsci));
    cbsci.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cbsci.attachmentCount = 1u;
    cbsci.pAttachments    = &cba;

    VkDynamicState dyns[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dsci;
    bs_mem_zero(NULL, &dsci, sizeof(dsci));
    dsci.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dsci.dynamicStateCount = 2u;
    dsci.pDynamicStates    = dyns;

    VkPipelineShaderStageCreateInfo st_tm[3];
    bs_mem_zero(NULL, st_tm, sizeof(st_tm));
    st_tm[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st_tm[0].stage  = VK_SHADER_STAGE_TASK_BIT_EXT;
    st_tm[0].module = sm_task;
    st_tm[0].pName  = "main";
    st_tm[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st_tm[1].stage  = VK_SHADER_STAGE_MESH_BIT_EXT;
    st_tm[1].module = sm_mesh_pay;
    st_tm[1].pName  = "main";
    st_tm[2].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st_tm[2].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    st_tm[2].module = sm_frag;
    st_tm[2].pName  = "main";

    VkPipelineShaderStageCreateInfo st_mo[2];
    bs_mem_zero(NULL, st_mo, sizeof(st_mo));
    st_mo[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st_mo[0].stage  = VK_SHADER_STAGE_MESH_BIT_EXT;
    st_mo[0].module = sm_mesh_only;
    st_mo[0].pName  = "main";
    st_mo[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    st_mo[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    st_mo[1].module = sm_frag;
    st_mo[1].pName  = "main";

    VkGraphicsPipelineCreateInfo gpci[2];
    bs_mem_zero(NULL, gpci, sizeof(gpci));
    for (int i = 0; i < 2; i++) {
        gpci[i].sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpci[i].pNext               = &prci;
        gpci[i].stageCount          = (i == 0) ? 3u : 2u;
        gpci[i].pStages             = (i == 0) ? st_tm : st_mo;
        gpci[i].pViewportState      = &vsci;
        gpci[i].pRasterizationState = &rsci;
        gpci[i].pMultisampleState   = &msci;
        gpci[i].pColorBlendState    = &cbsci;
        gpci[i].pDynamicState       = &dsci;
        gpci[i].layout              = pl;
    }
    VkPipeline pipes[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
    if (p_vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 2u, gpci, NULL, pipes) != VK_SUCCESS) {
        fprintf(stderr, "FAIL: vkCreateGraphicsPipelines\n");
        return 17;
    }

    /* Create 64x64 BGRA8 render target + readback buffer + indirect & count buffers */
    VkImageCreateInfo imgci;
    bs_mem_zero(NULL, &imgci, sizeof(imgci));
    imgci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imgci.imageType     = VK_IMAGE_TYPE_2D;
    imgci.format        = color_fmt;
    imgci.extent.width  = IMG_W;
    imgci.extent.height = IMG_H;
    imgci.extent.depth  = 1u;
    imgci.mipLevels     = 1u;
    imgci.arrayLayers   = 1u;
    imgci.samples       = VK_SAMPLE_COUNT_1_BIT;
    imgci.tiling        = VK_IMAGE_TILING_OPTIMAL;
    imgci.usage         = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage img = VK_NULL_HANDLE;
    p_vkCreateImage(dev, &imgci, NULL, &img);
    VkMemoryRequirements imr;
    p_vkGetImageMemoryRequirements(dev, img, &imr);
    VkMemoryAllocateInfo imai;
    bs_mem_zero(NULL, &imai, sizeof(imai));
    imai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    imai.allocationSize  = imr.size;
    imai.memoryTypeIndex = find_mem_type(&mp, imr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory img_mem = VK_NULL_HANDLE;
    p_vkAllocateMemory(dev, &imai, NULL, &img_mem);
    p_vkBindImageMemory(dev, img, img_mem, 0ull);

    VkImageViewCreateInfo ivci;
    bs_mem_zero(NULL, &ivci, sizeof(ivci));
    ivci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image                           = img;
    ivci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format                          = color_fmt;
    ivci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount     = 1u;
    ivci.subresourceRange.layerCount     = 1u;
    VkImageView iv = VK_NULL_HANDLE;
    p_vkCreateImageView(dev, &ivci, NULL, &iv);

    /* Host-visible buffer for readback (16384B) + indirect cmds (256B) + counts (64B) */
    VkBuffer rb_buf = VK_NULL_HANDLE, ind_buf = VK_NULL_HANDLE, cnt_buf = VK_NULL_HANDLE;
    VkDeviceMemory rb_mem = VK_NULL_HANDLE, ind_mem = VK_NULL_HANDLE, cnt_mem = VK_NULL_HANDLE;
    struct { VkDeviceSize sz; VkBufferUsageFlags u; VkBuffer *b; VkDeviceMemory *m; } bufs[3] = {
        { IMG_W * IMG_H * 4ull, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb_buf, &rb_mem },
        { 256ull,               VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &ind_buf, &ind_mem },
        { 64ull,                VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &cnt_buf, &cnt_mem },
    };
    for (int i = 0; i < 3; i++) {
        VkBufferCreateInfo bci;
        bs_mem_zero(NULL, &bci, sizeof(bci));
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size  = bufs[i].sz;
        bci.usage = bufs[i].u;
        p_vkCreateBuffer(dev, &bci, NULL, bufs[i].b);
        VkMemoryRequirements mr;
        p_vkGetBufferMemoryRequirements(dev, *bufs[i].b, &mr);
        VkMemoryAllocateInfo mai;
        bs_mem_zero(NULL, &mai, sizeof(mai));
        mai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize  = mr.size;
        mai.memoryTypeIndex = find_mem_type(&mp, mr.memoryTypeBits,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        p_vkAllocateMemory(dev, &mai, NULL, bufs[i].m);
        p_vkBindBufferMemory(dev, *bufs[i].b, *bufs[i].m, 0ull);
    }

    /* Populate indirect command buffer:
     *   offset 0:  {1, 1, 1} (for Pass 2 direct Indirect)
     *   offset 16: slot0={0, 0, 0}, slot1={1, 1, 1} (for Pass 3 count=1 & Pass 4 count=2) */
    uint32_t *ind_ptr = NULL;
    p_vkMapMemory(dev, ind_mem, 0ull, 256ull, 0u, (void **)&ind_ptr);
    bs_mem_zero(NULL, ind_ptr, 256u);
    ind_ptr[0] = 1u; ind_ptr[1] = 1u; ind_ptr[2] = 1u; /* offset 0 */
    /* offset 16 (index 4..9): slot0={0,0,0}, slot1={1,1,1} */
    ind_ptr[4] = 0u; ind_ptr[5] = 0u; ind_ptr[6] = 0u;
    ind_ptr[7] = 1u; ind_ptr[8] = 1u; ind_ptr[9] = 1u;
    p_vkUnmapMemory(dev, ind_mem);

    uint32_t *cnt_ptr = NULL;
    p_vkMapMemory(dev, cnt_mem, 0ull, 64ull, 0u, (void **)&cnt_ptr);
    cnt_ptr[0] = 1u; /* offset 0  -> count=1 (clamps slot 1) */
    cnt_ptr[4] = 2u; /* offset 16 -> count=2 (executes slot 1) */
    cnt_ptr[8] = 0u; /* offset 32 -> count=0 (clamps slot 0) */
    p_vkUnmapMemory(dev, cnt_mem);

    VkCommandPoolCreateInfo cpci;
    bs_mem_zero(NULL, &cpci, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool cp = VK_NULL_HANDLE;
    p_vkCreateCommandPool(dev, &cpci, NULL, &cp);
    VkCommandBufferAllocateInfo cbai;
    bs_mem_zero(NULL, &cbai, sizeof(cbai));
    cbai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool        = cp;
    cbai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    p_vkAllocateCommandBuffers(dev, &cbai, &cb);

    VkFenceCreateInfo fci;
    bs_mem_zero(NULL, &fci, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    VkFence fence = VK_NULL_HANDLE;
    p_vkCreateFence(dev, &fci, NULL, &fence);

    uint8_t got[5][4];
    bs_mem_zero(NULL, got, sizeof(got));
    const uint8_t exp_bgra[5][4] = {
        { 0u,   255u, 0u,   255u }, /* Pass 1: Task+Mesh+FS -> Green */
        { 255u, 0u,   0u,   255u }, /* Pass 2: MeshOnly Indirect -> Blue */
        { 0u,   0u,   255u, 255u }, /* Pass 3: Task+Mesh IndirectCount(count=1) -> Red clear preserved */
        { 0u,   255u, 0u,   255u }, /* Pass 4: Task+Mesh IndirectCount(count=2) -> Green */
        { 0u,   0u,   255u, 255u }, /* Pass 5: MeshOnly IndirectCount(count=0) -> Red clear preserved */
    };
    const char *pass_names[5] = {
        "DrawMeshTasksEXT(Task+Mesh+FS)",
        "DrawMeshTasksIndirectEXT(MeshOnly)",
        "DrawMeshTasksIndirectCountEXT(Task+Mesh,count=1_clamp)",
        "DrawMeshTasksIndirectCountEXT(Task+Mesh,count=2_draw)",
        "DrawMeshTasksIndirectCountEXT(MeshOnly,count=0_clamp)",
    };

    for (int pass = 0; pass < 5; pass++) {
        p_vkResetCommandBuffer(cb, 0u);
        p_vkResetFences(dev, 1u, &fence);
        VkCommandBufferBeginInfo cbbi;
        bs_mem_zero(NULL, &cbbi, sizeof(cbbi));
        cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        p_vkBeginCommandBuffer(cb, &cbbi);

        VkRenderingAttachmentInfo att;
        bs_mem_zero(NULL, &att, sizeof(att));
        att.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        att.imageView   = iv;
        att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
        att.clearValue.color.float32[0] = (pass >= 2) ? 1.0f : 0.0f;
        att.clearValue.color.float32[1] = 0.0f;
        att.clearValue.color.float32[2] = 0.0f;
        att.clearValue.color.float32[3] = 1.0f;

        VkRenderingInfo ri;
        bs_mem_zero(NULL, &ri, sizeof(ri));
        ri.sType                    = VK_STRUCTURE_TYPE_RENDERING_INFO;
        ri.renderArea.extent.width  = IMG_W;
        ri.renderArea.extent.height = IMG_H;
        ri.layerCount               = 1u;
        ri.colorAttachmentCount     = 1u;
        ri.pColorAttachments        = &att;

        p_vkCmdBeginRendering(cb, &ri);
        VkViewport vp = { 0.0f, 0.0f, (float)IMG_W, (float)IMG_H, 0.0f, 1.0f };
        VkRect2D   sc = { { 0, 0 }, { IMG_W, IMG_H } };
        p_vkCmdSetViewport(cb, 0u, 1u, &vp);
        p_vkCmdSetScissor(cb, 0u, 1u, &sc);
        p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipes[(pass == 1 || pass == 4) ? 1 : 0]);

        if (pass == 0) {
            p_vkCmdDrawMeshTasksEXT(cb, 1u, 1u, 1u);
        } else if (pass == 1) {
            p_vkCmdDrawMeshTasksIndirectEXT(cb, ind_buf, 0ull, 1u, 12u);
        } else if (pass == 2) {
            p_vkCmdDrawMeshTasksIndirectCountEXT(cb, ind_buf, 16ull, cnt_buf, 0ull, 2u, 12u);
        } else if (pass == 3) {
            p_vkCmdDrawMeshTasksIndirectCountEXT(cb, ind_buf, 16ull, cnt_buf, 16ull, 2u, 12u);
        } else {
            p_vkCmdDrawMeshTasksIndirectCountEXT(cb, ind_buf, 0ull, cnt_buf, 32ull, 1u, 12u);
        }
        p_vkCmdEndRendering(cb);

        VkBufferImageCopy bic;
        bs_mem_zero(NULL, &bic, sizeof(bic));
        bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        bic.imageSubresource.layerCount = 1u;
        bic.imageExtent.width           = IMG_W;
        bic.imageExtent.height          = IMG_H;
        bic.imageExtent.depth           = 1u;
        p_vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb_buf, 1u, &bic);
        p_vkEndCommandBuffer(cb);

        VkSubmitInfo si;
        bs_mem_zero(NULL, &si, sizeof(si));
        si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1u;
        si.pCommandBuffers    = &cb;
        p_vkQueueSubmit(q, 1u, &si, fence);
        p_vkWaitForFences(dev, 1u, &fence, VK_TRUE, 10000000000ull);

        uint8_t *px = NULL;
        p_vkMapMemory(dev, rb_mem, 0ull, IMG_W * IMG_H * 4ull, 0u, (void **)&px);
        size_t center = ((size_t)(IMG_H / 2u) * IMG_W + (IMG_W / 2u)) * 4u;
        bs_mem_copy(NULL, got[pass], 4u, px + center, 4u);
        p_vkUnmapMemory(dev, rb_mem);

        if (got[pass][0] != exp_bgra[pass][0] || got[pass][1] != exp_bgra[pass][1] ||
            got[pass][2] != exp_bgra[pass][2] || got[pass][3] != exp_bgra[pass][3]) {
            fprintf(stderr, "FAIL: Pass %d [%s] pixel BGRA=(%u,%u,%u,%u) expected (%u,%u,%u,%u)\n",
                    pass + 1, pass_names[pass],
                    got[pass][0], got[pass][1], got[pass][2], got[pass][3],
                    exp_bgra[pass][0], exp_bgra[pass][1], exp_bgra[pass][2], exp_bgra[pass][3]);
            return 20 + pass;
        }
    }

    printf("WINE_MESH_SHADER_PASS: ext=1 feats=(1,1) pref_wg=(%u,%u) p1=GREEN p2=BLUE p3=RED_CLAMP p4=GREEN_UNCLAMP p5=RED_MO_CLAMP\n",
           mprop.maxPreferredTaskWorkGroupInvocations, mprop.maxPreferredMeshWorkGroupInvocations);

    p_vkDestroyFence(dev, fence, NULL);
    p_vkDestroyCommandPool(dev, cp, NULL);
    for (int i = 0; i < 3; i++) {
        p_vkDestroyBuffer(dev, *bufs[i].b, NULL);
        p_vkFreeMemory(dev, *bufs[i].m, NULL);
    }
    p_vkDestroyImageView(dev, iv, NULL);
    p_vkDestroyImage(dev, img, NULL);
    p_vkFreeMemory(dev, img_mem, NULL);
    p_vkDestroyPipeline(dev, pipes[0], NULL);
    p_vkDestroyPipeline(dev, pipes[1], NULL);
    p_vkDestroyPipelineLayout(dev, pl, NULL);
    for (int i = 0; i < 4; i++) p_vkDestroyShaderModule(dev, *mods[i].out, NULL);
    p_vkDestroyDevice(dev, NULL);
    p_vkDestroyInstance(inst, NULL);
    return 0;
}
