/*
 * Blacksmith/shopkeep/runner/include/bs_shopkeep_reg.h
 * Sealed Pure-C23 atomic Wine `.reg` file editor and NGX Authenticode
 * root-certificate seeder owned by Shopkeep (Bellows-only, zero Python).
 */
#ifndef BS_SHOPKEEP_REG_H
#define BS_SHOPKEEP_REG_H

#ifdef __cplusplus
extern "C" {
#endif

#define BS_REG_OK          0
#define BS_REG_ERR_INVALID (-1)
#define BS_REG_ERR_NOENT   (-2)
#define BS_REG_ERR_IO      (-3)
#define BS_REG_ERR_NOMEM   (-4)

int bs_shopkeep_reg_upsert(const char *reg_path, const char *section,
                           const char *value_name, const char *value_rhs,
                           const char *prev_backup_path_or_null);

int bs_shopkeep_reg_restore_value(const char *reg_path, const char *section,
                                  const char *value_name, const char *prev_backup_path);

int bs_shopkeep_reg_seed_ngx_root_json(const char *sys_reg_path, const char *root_json_path);

#ifdef __cplusplus
}
#endif

#endif /* BS_SHOPKEEP_REG_H */
