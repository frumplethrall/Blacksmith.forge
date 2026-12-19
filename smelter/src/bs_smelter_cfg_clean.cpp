/*
 * Blacksmith/smelter/src/bs_smelter_cfg_clean.cpp
 * Layer 2a leaf: CFG reachability pruning, RPO compaction, and canonicalization.
 */
#include "bs_smelter_compiler_internal.hpp"
#include "bs_bellows_mem_cpp.hpp"

#include <utility>
namespace bs::mir {

namespace {

void add_unique_bb(bs_mem::Vec<uint32_t> &v, uint32_t x) {
  for (uint32_t e : v) {
    if (e == x) return;
  }
  v.push_back(x);
}

bool is_cfg_term(Op op) {
  return op == Op::Br || op == Op::CondBr || op == Op::Ret || op == Op::RetVoid;
}

}  // namespace

void clean_and_canonicalize_cfg(Module &mod, FuncId entry) {
  Function &fn = mod.funcs[entry.id];
  const uint32_t n = static_cast<uint32_t>(fn.blocks.size());
  if (n == 0u) return;

  /* 1. Strip instructions after the first terminator, hoist any misplaced Phis to
   * block head, close unterminated blocks cleanly, and fold CondBr(c, X, X) -> Br(X). */
  for (BasicBlock &bb : fn.blocks) {
    size_t term_idx = bb.insts.size();
    for (size_t i = 0u; i < bb.insts.size(); i++) {
      if (is_cfg_term(bb.insts[i].op)) {
        term_idx = i;
        break;
      }
    }
    if (term_idx < bb.insts.size()) {
      if (term_idx + 1u < bb.insts.size()) {
        bb.insts.resize(term_idx + 1u);
      }
    } else {
      Inst term;
      if (fn.ret_type == mod.ty_void()) {
        term.op = Op::RetVoid;
        term.type = mod.ty_void();
      } else {
        term.op = Op::Ret;
        term.type = mod.ty_void();
        term.args = {mod.c_undef(fn.ret_type)};
      }
      bb.insts.push_back(std::move(term));
    }

    /* Guarantee all Op::Phi sit contiguously at the start of the block. */
    bool seen_non_phi = false;
    bool need_hoist = false;
    for (const Inst &ins : bb.insts) {
      if (ins.op == Op::Phi) {
        if (seen_non_phi) { need_hoist = true; break; }
      } else {
        seen_non_phi = true;
      }
    }
    if (need_hoist) {
      bs_mem::Vec<Inst> reordered;
      reordered.reserve(bb.insts.size());
      for (Inst &ins : bb.insts) {
        if (ins.op == Op::Phi) reordered.push_back(std::move(ins));
      }
      for (Inst &ins : bb.insts) {
        if (ins.op != Op::Phi) reordered.push_back(std::move(ins));
      }
      bb.insts = std::move(reordered);
    }

    Inst &term = bb.insts.back();
    if (term.op == Op::CondBr && term.target0 == term.target1) {
      term.op = Op::Br;
      term.args.clear();
      term.target1 = BlockId{};
    }
  }

  /* Compute reverse postorder (RPO) from block 0 so unreachable blocks are pruned
   * and every dominator strictly precedes every block it dominates (required by
   * AIR bitcode value numbering after multi-block helper inlining). */
  bs_mem::Vec<uint8_t> vis(n, 0u);
  bs_mem::Vec<std::pair<uint32_t, uint8_t>> stk;
  bs_mem::Vec<uint32_t> po;
  po.reserve(n);
  vis[0] = 1u;
  stk.push_back({0u, 0u});
  while (!stk.empty()) {
    auto &top = stk.back();
    uint32_t b = top.first;
    uint8_t st = top.second++;
    const BasicBlock &bb = fn.blocks[b];
    uint32_t nxt = UINT32_MAX;
    if (!bb.insts.empty()) {
      const Inst &term = bb.insts.back();
      if (st == 0u && (term.op == Op::Br || term.op == Op::CondBr) && term.target0.id < n) {
        nxt = term.target0.id;
      } else if (st == 1u && term.op == Op::CondBr && term.target1.id < n) {
        nxt = term.target1.id;
      }
    }
    if (nxt != UINT32_MAX) {
      if (!vis[nxt]) {
        vis[nxt] = 1u;
        stk.push_back({nxt, 0u});
      }
    } else if (st >= 2u || bb.insts.empty() ||
               (bb.insts.back().op != Op::Br && bb.insts.back().op != Op::CondBr) ||
               (st >= 1u && bb.insts.back().op == Op::Br)) {
      po.push_back(b);
      stk.pop_back();
    }
  }

  bs_mem::Vec<uint32_t> rpo(po.rbegin(), po.rend());
  bs_mem::Vec<uint32_t> remap_bb(n, UINT32_MAX);
  bool identity = (rpo.size() == n);
  for (uint32_t i = 0u; i < rpo.size(); i++) {
    remap_bb[rpo[i]] = i;
    if (rpo[i] != i) identity = false;
  }

  /* Record exact live incoming CFG edges among reachable blocks before moving blocks. */
  bs_mem::Vec<bs_mem::Vec<uint32_t>> live_preds(n);
  for (uint32_t old_b : rpo) {
    const BasicBlock &bb = fn.blocks[old_b];
    if (bb.insts.empty()) continue;
    const Inst &term = bb.insts.back();
    if ((term.op == Op::Br || term.op == Op::CondBr) && term.target0.id < n && remap_bb[term.target0.id] != UINT32_MAX) {
      add_unique_bb(live_preds[term.target0.id], old_b);
    }
    if (term.op == Op::CondBr && term.target1.id < n && remap_bb[term.target1.id] != UINT32_MAX) {
      add_unique_bb(live_preds[term.target1.id], old_b);
    }
  }

  bs_mem::Vec<BasicBlock> kept;
  kept.reserve(rpo.size());
  for (uint32_t old_b : rpo) {
    BasicBlock bb = std::move(fn.blocks[old_b]);
    const auto &preds_of_b = live_preds[old_b];
    for (Inst &ins : bb.insts) {
      if (ins.op == Op::Br || ins.op == Op::CondBr) {
        ins.target0 = BlockId{remap_bb[ins.target0.id]};
        if (ins.op == Op::CondBr) ins.target1 = BlockId{remap_bb[ins.target1.id]};
      } else if (ins.op == Op::Phi) {
        bs_mem::Vec<PhiIncoming> clean;
        clean.reserve(ins.phi_in.size());
        for (const PhiIncoming &in : ins.phi_in) {
          if (in.block.id < n && remap_bb[in.block.id] != UINT32_MAX) {
            bool is_live_pred = false;
            for (uint32_t p : preds_of_b) {
              if (p == in.block.id) { is_live_pred = true; break; }
            }
            if (!is_live_pred) continue;
            BlockId nb{remap_bb[in.block.id]};
            bool dup = false;
            for (const PhiIncoming &ex : clean) {
              if (ex.block == nb) { dup = true; break; }
            }
            if (!dup) clean.push_back({in.val, nb});
          }
        }
        ins.phi_in = std::move(clean);
      }
    }
    kept.push_back(std::move(bb));
  }
  (void)identity;
  fn.blocks = std::move(kept);

  /* Merge single-predecessor unconditional fallthrough blocks in O(N) with a single final compaction. */
  const uint32_t nb = static_cast<uint32_t>(fn.blocks.size());
  bs_mem::Vec<uint32_t> pcnt(nb, 0u);
  for (uint32_t b = 0u; b < nb; b++) {
    if (fn.blocks[b].insts.empty()) continue;
    const Inst &t = fn.blocks[b].insts.back();
    if (t.op == Op::Br && t.target0.id < nb) pcnt[t.target0.id]++;
    else if (t.op == Op::CondBr) {
      if (t.target0.id < nb) pcnt[t.target0.id]++;
      if (t.target1.id < nb) pcnt[t.target1.id]++;
    }
  }
  bs_mem::Vec<uint8_t> alive(nb, 1u);
  bs_mem::Vec<uint32_t> owner(nb);
  for (uint32_t b = 0u; b < nb; b++) owner[b] = b;
  bool any_merged = false;
  for (uint32_t a = 0u; a < nb; a++) {
    if (!alive[a]) continue;
    while (!fn.blocks[a].insts.empty() && fn.blocks[a].insts.back().op == Op::Br) {
      uint32_t b = fn.blocks[a].insts.back().target0.id;
      if (b == 0u || b == a || b >= nb || !alive[b] || pcnt[b] != 1u) break;
      if (!fn.blocks[b].insts.empty() && fn.blocks[b].insts[0].op == Op::Phi) break;
      fn.blocks[a].insts.pop_back();
      for (Inst &bi : fn.blocks[b].insts) fn.blocks[a].insts.push_back(std::move(bi));
      fn.blocks[b].insts.clear();
      alive[b] = 0u;
      owner[b] = a;
      any_merged = true;
    }
  }
  if (any_merged) {
    /* Resolve transitive merges (if C merged into B before B merged into A). */
    for (uint32_t i = 0u; i < nb; i++) {
      uint32_t cur = owner[i];
      while (owner[cur] != cur) cur = owner[cur];
      owner[i] = cur;
    }
    bs_mem::Vec<uint32_t> rem(nb, UINT32_MAX);
    uint32_t ni = 0u;
    for (uint32_t i = 0u; i < nb; i++) {
      if (alive[i]) rem[i] = ni++;
    }
    bs_mem::Vec<BasicBlock> comp;
    comp.reserve(ni);
    for (uint32_t i = 0u; i < nb; i++) {
      if (!alive[i]) continue;
      BasicBlock blk = std::move(fn.blocks[i]);
      for (Inst &ins : blk.insts) {
        if (ins.op == Op::Br || ins.op == Op::CondBr) {
          ins.target0 = BlockId{rem[owner[ins.target0.id]]};
          if (ins.op == Op::CondBr) ins.target1 = BlockId{rem[owner[ins.target1.id]]};
        } else if (ins.op == Op::Phi) {
          for (PhiIncoming &in : ins.phi_in) in.block = BlockId{rem[owner[in.block.id]]};
        }
      }
      comp.push_back(std::move(blk));
    }
    fn.blocks = std::move(comp);
  }
}

void prune_unreachable_blocks(Module &mod, FuncId entry) {
  clean_and_canonicalize_cfg(mod, entry);
}

}  // namespace bs::mir
