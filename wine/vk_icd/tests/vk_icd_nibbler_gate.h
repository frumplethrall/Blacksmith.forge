/*
 * Blacksmith/wine/vk_icd/tests/vk_icd_nibbler_gate.h
 * Shared pure-C23 black-box BS_NIBBLER zero-unexpected-fault gate for Vulkan ICD GPU suites.
 * Uses only public BS_NIBBLER_DIR log output; ZERO internal headers, ZERO static inline.
 */
#ifndef VK_ICD_NIBBLER_GATE_H
#define VK_ICD_NIBBLER_GATE_H

int   vk_icd_nibbler_gate_begin(char out_dir[128], const char *tag);
/* Returns NUL-terminated log text allocated via bs_mem_host_alloc; caller frees with bs_mem_host_free(NULL, p). */
char *vk_icd_nibbler_gate_read_log(const char *dir);
int   vk_icd_nibbler_gate_verify_and_clean(const char *dir, const char *suite_name);

#endif /* VK_ICD_NIBBLER_GATE_H */
