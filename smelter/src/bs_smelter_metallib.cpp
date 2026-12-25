// bs_mir_metallib.cpp: Apple MTLB v1.2.9 metallib container packer for Blacksmith MIR.
#include "bs_smelter_compiler_internal.hpp"
#include "bs_bellows_hash.h"

#include <string.h>

namespace bs::mir {

namespace {

// DMX-0581: the container's minimum OS and AIR version (VERS) are written for macOS 26, with bs_mir_bitcode.cpp's.
static_assert(BS_OSX_DEPLOYMENT_MAJOR >= 26, "Metal 4.0 AIR 2.8 requires macOS 26+");

void append_u8(bs_mem::Vec<uint8_t> &out, uint8_t v) {
  out.push_back(v);
}

void append_u16(bs_mem::Vec<uint8_t> &out, uint16_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void append_u32(bs_mem::Vec<uint8_t> &out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void append_u64(bs_mem::Vec<uint8_t> &out, uint64_t v) {
  for (uint32_t s = 0u; s < 64u; s += 8u) {
    out.push_back(static_cast<uint8_t>((v >> s) & 0xFFu));
  }
}

void append_bytes(bs_mem::Vec<uint8_t> &out, const void *ptr, size_t len) {
  const auto *p = static_cast<const uint8_t *>(ptr);
  out.insert(out.end(), p, p + len);
}

void append_tag(bs_mem::Vec<uint8_t> &out, const char tag[4], const void *data, uint16_t len) {
  append_bytes(out, tag, 4u);
  append_u16(out, len);
  if (len > 0u) append_bytes(out, data, len);
}

bool fn_uses_fc(const Function &fn) {
  for (const BasicBlock &bb : fn.blocks) {
    for (const Inst &ins : bb.insts) {
      if (ins.op == Op::LoadFc) return true;
    }
  }
  return false;
}

bs_mem::Vec<uint8_t> build_pub_meta(const Module &mod, const Function &fn) {
  bs_mem::Vec<uint8_t> body;
  if (fn_uses_fc(fn) && !mod.func_constants.empty()) {
    if (mod.func_constants.size() > 0xFFFFu) return {};
    bs_mem::Vec<uint8_t> cnst;
    append_u16(cnst, static_cast<uint16_t>(mod.func_constants.size()));
    for (const FunctionConstant &fc : mod.func_constants) {
      if (fc.index > 0xFFFFu) return {};
      append_bytes(cnst, fc.name.data(), fc.name.size() + 1u);
      append_u8(cnst, static_cast<uint8_t>(fc.type));
      append_u16(cnst, static_cast<uint16_t>(fc.index));
      append_u8(cnst, 1u);
    }
    if (cnst.size() > 0xFFFFu) return {};
    append_tag(body, "CNST", cnst.data(), static_cast<uint16_t>(cnst.size()));
  }
  append_bytes(body, "ENDT", 4u);
  bs_mem::Vec<uint8_t> out;
  append_u32(out, static_cast<uint32_t>(body.size()));
  append_bytes(out, body.data(), body.size());
  return out;
}

bs_mem::Vec<uint8_t> build_priv_meta() {
  bs_mem::Vec<uint8_t> out;
  append_u32(out, 4u);
  append_bytes(out, "ENDT", 4u);
  return out;
}

struct PackedEntry {
  bs_mem::Str name;
  uint8_t stage = 0;
  bs_mem::Vec<uint8_t> pub_meta;
  bs_mem::Vec<uint8_t> priv_meta;
  bs_mem::Vec<uint8_t> bitcode;
  uint8_t hash[BS_HASH_SHA256_LEN];
};

bs_mem::Vec<uint8_t> build_func_entry(const Module &mod, const PackedEntry &e, uint64_t pub_off,
                                      uint64_t priv_off, uint64_t bc_off) {
  if (e.name.size() + 1u > 0xFFFFu) return {};
  bs_mem::Vec<uint8_t> tags;
  append_tag(tags, "NAME", e.name.c_str(), static_cast<uint16_t>(e.name.size() + 1u));
  append_tag(tags, "TYPE", &e.stage, 1u);
  append_tag(tags, "HASH", e.hash, BS_HASH_SHA256_LEN);
  const uint64_t mdsz = e.bitcode.size();
  append_tag(tags, "MDSZ", &mdsz, 8u);
  const uint64_t offt[3] = {pub_off, priv_off, bc_off};
  append_tag(tags, "OFFT", offt, 24u);
  const uint16_t vers[4] = {2u, static_cast<uint16_t>(mod.air_ver_minor),
                            static_cast<uint16_t>(mod.metal_ver_major),
                            static_cast<uint16_t>(mod.metal_ver_minor)};
  append_tag(tags, "VERS", vers, 8u);
  append_bytes(tags, "ENDT", 4u);

  bs_mem::Vec<uint8_t> out;
  append_u32(out, static_cast<uint32_t>(4u + tags.size()));
  append_bytes(out, tags.data(), tags.size());
  return out;
}

}  // namespace

bs_mem::Vec<uint8_t> emit_metallib(const Module &mod) {
  bs_mem::Vec<PackedEntry> entries;
  for (uint32_t i = 0; i < mod.funcs.size(); i++) {
    const Function &fn = mod.funcs[i];
    if (fn.is_decl) continue;
    PackedEntry e;
    e.name = fn.name;
    e.stage = static_cast<uint8_t>(fn.stage);
    e.pub_meta = build_pub_meta(mod, fn);
    if (e.pub_meta.empty()) return {};
    e.priv_meta = build_priv_meta();
    e.bitcode = emit_entry_bitcode(mod, FuncId{i});
    if (e.bitcode.empty()) return {};  // DMX-0580: an entry the emitter refused; no library without it
    bs_hash_sha256(e.bitcode.data(), e.bitcode.size(), e.hash);
    entries.push_back(std::move(e));
  }
  if (entries.empty()) return {};

  bs_mem::Vec<uint8_t> func_list;
  bs_mem::Vec<uint8_t> pub_region;
  bs_mem::Vec<uint8_t> priv_region;
  bs_mem::Vec<uint8_t> bc_region;

  for (const PackedEntry &e : entries) {
    const uint64_t pub_off = pub_region.size();
    const uint64_t priv_off = priv_region.size();
    const uint64_t bc_off = bc_region.size();
    const bs_mem::Vec<uint8_t> ent = build_func_entry(mod, e, pub_off, priv_off, bc_off);
    if (ent.empty()) return {};
    append_bytes(func_list, ent.data(), ent.size());
    append_bytes(pub_region, e.pub_meta.data(), e.pub_meta.size());
    append_bytes(priv_region, e.priv_meta.data(), e.priv_meta.size());
    append_bytes(bc_region, e.bitcode.data(), e.bitcode.size());
  }

  const uint64_t fl_off = 88u;
  const uint64_t fl_sz = func_list.size();
  const uint64_t pm_off = fl_off + 4u + fl_sz + 4u;  // count + entries + extended-header ENDT
  const uint64_t pm_sz = pub_region.size();
  const uint64_t pr_off = pm_off + pm_sz;
  const uint64_t pr_sz = priv_region.size();
  const uint64_t bc_off = pr_off + pr_sz;
  const uint64_t bc_sz = bc_region.size();
  const uint64_t total = bc_off + bc_sz;

  bs_mem::Vec<uint8_t> out;
  out.reserve(total);
  append_bytes(out, "MTLB", 4u);
  append_u16(out, 0x8001u);  // macOS target bit | container major 1
  append_u16(out, 2u);       // container minor 2
  append_u16(out, 9u);       // container bugfix 9
  append_u8(out, 0u);        // METALLIB_EXECUTE
  append_u8(out, 0x81u);     // platform macOS (64-bit)
  append_u16(out, (mod.air_ver_minor >= 9u) ? 27u : 26u);  // min macOS major
  append_u16(out, (mod.air_ver_minor >= 9u) ? 2u : 0u);    // min macOS minor
  append_u64(out, total);
  append_u64(out, fl_off);
  append_u64(out, fl_sz);
  append_u64(out, pm_off);
  append_u64(out, pm_sz);
  append_u64(out, pr_off);
  append_u64(out, pr_sz);
  append_u64(out, bc_off);
  append_u64(out, bc_sz);
  append_u32(out, static_cast<uint32_t>(entries.size()));
  append_bytes(out, func_list.data(), func_list.size());
  append_bytes(out, "ENDT", 4u);
  append_bytes(out, pub_region.data(), pub_region.size());
  append_bytes(out, priv_region.data(), priv_region.size());
  append_bytes(out, bc_region.data(), bc_region.size());
  return out;
}

}  // namespace bs::mir
