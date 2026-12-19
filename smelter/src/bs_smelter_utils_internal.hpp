/*
 * Blacksmith/smelter/src/bs_smelter_utils_internal.hpp
 * Smelter-private utility shader builder declarations shared only inside smelter/src/.
 */
#ifndef BS_SMELTER_UTILS_INTERNAL_HPP
#define BS_SMELTER_UTILS_INTERNAL_HPP

#include "bs_smelter_compiler_internal.hpp"

namespace forge_air {

struct FsTriOut {
  ValueId pos;
  ValueId tx;
  ValueId ty;
};

uint32_t             util_buf_slot(const bs_smelter_util_cfg_t *cfg, uint32_t idx);
uint32_t             util_tex_slot(const bs_smelter_util_cfg_t *cfg, uint32_t idx);
uint32_t             util_smp_slot(const bs_smelter_util_cfg_t *cfg, uint32_t idx);
const char          *util_entry_name(const bs_smelter_util_cfg_t *cfg, uint32_t idx,
                                     const char *def_name);
FsTriOut             emit_fullscreen_tri_pos(Module &mod, Builder &b, ValueId vid, ValueId z, bool need_uv);
bs_mem::Vec<uint8_t> build_blit_metallib(const bs_smelter_util_cfg_t *cfg);
bs_mem::Vec<uint8_t> build_clear_metallib(const bs_smelter_util_cfg_t *cfg);
bs_mem::Vec<uint8_t> build_ind_clamp_metallib(const bs_smelter_util_cfg_t *cfg);
ParamMeta            make_buf_pm(uint32_t loc, uint32_t as, bool writable, uint32_t esz, uint32_t eal,
                                 const char *tname, const char *aname);
ParamMeta            make_gid_pm();
bs_mem::Vec<uint8_t> build_util_core_metallib(uint32_t kind, const bs_smelter_util_cfg_t *cfg);
bs_mem::Vec<uint8_t> build_util_metallib(uint32_t kind, const bs_smelter_util_cfg_t *cfg);

}  // namespace forge_air

#endif /* BS_SMELTER_UTILS_INTERNAL_HPP */
