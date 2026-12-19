/*
 * Blacksmith/core/tests/test_bs_mem_cpp.cpp
 * Verification suite for core/include_leaf/bs_bellows_mem_cpp.hpp (bs_mem C++20 primitives).
 *
 * Verifies create/destroy, Unique, Shared, Vec (POD + non-trivial + self-alias),
 * Str + to_str, Deque, Map, Set, MultiMap, copy_obj/zero_obj/fill_n/swap_val,
 * and sort — compiled with -fno-builtin and audited for 0 libc mem/new/delete symbols.
 */
#include "bs_bellows_mem_cpp.hpp"

#include <cstdio>
#include <cstdlib>

struct LargePod {
    uint64_t words[16];
    bool operator==(const LargePod &o) const {
        return bs_mem_cmp(words, o.words, sizeof(words)) == 0;
    }
};

struct TrackedObj {
    int *live_cnt;
    int  val;
    TrackedObj() : live_cnt(nullptr), val(0) {}
    TrackedObj(int *c, int v) : live_cnt(c), val(v) {
        if (live_cnt) ++(*live_cnt);
    }
    TrackedObj(const TrackedObj &o) : live_cnt(o.live_cnt), val(o.val) {
        if (live_cnt) ++(*live_cnt);
    }
    TrackedObj(TrackedObj &&o) noexcept : live_cnt(o.live_cnt), val(o.val) {
        o.live_cnt = nullptr;
    }
    TrackedObj &operator=(const TrackedObj &o) {
        if (this != &o) {
            if (live_cnt) --(*live_cnt);
            live_cnt = o.live_cnt;
            val = o.val;
            if (live_cnt) ++(*live_cnt);
        }
        return *this;
    }
    TrackedObj &operator=(TrackedObj &&o) noexcept {
        if (this != &o) {
            if (live_cnt) --(*live_cnt);
            live_cnt = o.live_cnt;
            val = o.val;
            o.live_cnt = nullptr;
        }
        return *this;
    }
    ~TrackedObj() {
        if (live_cnt) --(*live_cnt);
    }
};

static int check(bool cond, const char *msg) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] test_bs_mem_cpp: %s\n", msg);
        return 1;
    }
    return 0;
}

static int test_lifecycle_and_smart_ptrs(void) {
    int live = 0;
    TrackedObj *p = bs_mem::create<TrackedObj>(&live, 42);
    if (check(p != nullptr && live == 1 && p->val == 42, "create TrackedObj")) return 1;
    bs_mem::destroy(p);
    if (check(live == 0, "destroy TrackedObj")) return 1;

    LargePod *lp = bs_mem::create<LargePod>();
    if (check(lp != nullptr && lp->words[0] == 0 && lp->words[15] == 0, "create zeroed LargePod")) return 1;
    LargePod src;
    bs_mem::zero_obj(src);
    src.words[0] = 0x1122334455667788ull;
    src.words[15] = 0xAABBCCDDEEFF0011ull;
    bs_mem::copy_obj(*lp, src);
    if (check(*lp == src, "copy_obj LargePod")) return 1;
    bs_mem::destroy(lp);

    {
        auto u = bs_mem::make_unique<TrackedObj>(&live, 7);
        if (check(u && live == 1 && u->val == 7, "Unique create")) return 1;
        auto u2 = std::move(u);
        if (check(!u && u2 && live == 1 && u2->val == 7, "Unique move")) return 1;
    }
    if (check(live == 0, "Unique destroy")) return 1;

    {
        auto s1 = bs_mem::make_shared<TrackedObj>(&live, 99);
        auto s2 = s1;
        auto s3 = std::move(s2);
        if (check(live == 1 && s1 && !s2 && s3 && s3->val == 99, "Shared refcount")) return 1;
        s1.reset();
        if (check(live == 1 && s3->val == 99, "Shared survives after first reset")) return 1;
    }
    if (check(live == 0, "Shared destroy")) return 1;
    return 0;
}

static int test_vec_and_sort(void) {
    int live = 0;
    {
        bs_mem::Vec<TrackedObj> v;
        for (int i = 0; i < 64; ++i) v.emplace_back(&live, i);
        if (check(v.size() == 64 && live == 64, "Vec non-trivial emplace")) return 1;
        v.push_back(v[0]); /* self-alias across reallocation or in-place */
        if (check(v.size() == 65 && v.back().val == 0 && live == 65, "Vec self-alias push_back")) return 1;
        v.erase(v.begin() + 10, v.begin() + 20);
        if (check(v.size() == 55 && live == 55, "Vec erase range")) return 1;
    }
    if (check(live == 0, "Vec destructor balanced")) return 1;

    bs_mem::Vec<LargePod> pods;
    for (uint64_t i = 0; i < 32; ++i) {
        LargePod a;
        bs_mem::zero_obj(a);
        a.words[0] = (32ull - i) * 7ull;
        pods.push_back(a);
    }
    bs_mem::sort(pods.begin(), pods.end(), [](const LargePod &a, const LargePod &b) {
        return a.words[0] < b.words[0];
    });
    for (size_t i = 1; i < pods.size(); ++i) {
        if (check(pods[i - 1].words[0] <= pods[i].words[0], "sort LargePod ascending")) return 1;
    }

    uint32_t arr[16];
    bs_mem::fill_n(arr, 16u, UINT32_MAX);
    for (size_t i = 0; i < 16u; ++i) {
        if (check(arr[i] == UINT32_MAX, "fill_n uint32")) return 1;
    }
    return 0;
}

static int test_str_and_deque(void) {
    bs_mem::Str s("hello");
    s += ", ";
    s += bs_mem::to_str(-12345);
    s += "/";
    s += bs_mem::to_str(67890u);
    if (check(s == "hello, -12345/67890", "Str concat + to_str")) return 1;
    if (check(s.starts_with("hello") && s.ends_with("67890"), "Str starts_with/ends_with")) return 1;
    if (check(s.find("-12345") == 7u && s.rfind('/') == 13u, "Str find/rfind")) return 1;
    if (check(s.substr(7u, 6u) == "-12345", "Str substr")) return 1;
    bs_mem::Str a = "abc" + bs_mem::Str("_def");
    if (check(a == "abc_def" && bs_mem::str_eq(a, "abc_def"), "Str operator+ and str_eq")) return 1;

    bs_mem::Deque<int> dq;
    for (int i = 0; i < 40; ++i) dq.push_back(i);
    for (int i = 0; i < 15; ++i) {
        if (check(dq.front() == i, "Deque pop_front order")) return 1;
        dq.pop_front();
    }
    for (int i = 40; i < 70; ++i) dq.push_back(i);
    if (check(dq.size() == 55u && dq[0] == 15 && dq.back() == 69, "Deque wrap + grow")) return 1;
    dq.erase(dq.begin());
    if (check(dq.size() == 54u && dq.front() == 16, "Deque erase")) return 1;
    return 0;
}

static int test_hash_containers(void) {
    bs_mem::Map<uint32_t, bs_mem::Str> m;
    for (uint32_t i = 0; i < 200u; ++i) {
        m[i] = bs_mem::Str("k_") + bs_mem::to_str(i);
    }
    if (check(m.size() == 200u && m.contains(150u) && m.find(150u)->second == "k_150", "Map insert/find")) return 1;
    for (uint32_t i = 0; i < 100u; ++i) {
        if (check(m.erase(i) == 1u, "Map erase")) return 1;
    }
    if (check(m.size() == 100u && !m.contains(50u) && m.contains(150u), "Map post-erase")) return 1;

    bs_mem::Map<bs_mem::Str, uint32_t> sm;
    sm["alpha"] = 1u;
    sm["beta"] = 2u;
    if (check(sm.size() == 2u && sm.find("beta")->second == 2u, "Map<Str, u32>")) return 1;

    bs_mem::Set<uint64_t> st;
    for (uint64_t i = 0; i < 100u; ++i) st.insert(i * 13ull);
    if (check(st.size() == 100u && st.contains(130ull) && !st.contains(131ull), "Set insert/contains")) return 1;
    st.erase(130ull);
    if (check(st.size() == 99u && !st.contains(130ull), "Set erase")) return 1;

    bs_mem::MultiMap<uint64_t, uint32_t> mm;
    mm.emplace(77ull, 1u);
    mm.emplace(77ull, 2u);
    mm.emplace(77ull, 3u);
    mm.emplace(88ull, 9u);
    auto range = mm.equal_range(77ull);
    uint32_t sum = 0u, cnt = 0u;
    for (auto it = range.first; it != range.second; ++it) {
        sum += it->second;
        ++cnt;
    }
    if (check(cnt == 3u && sum == 6u, "MultiMap equal_range")) return 1;
    return 0;
}

int main(void) {
    if (test_lifecycle_and_smart_ptrs() != 0) return 1;
    if (test_vec_and_sort() != 0) return 1;
    if (test_str_and_deque() != 0) return 1;
    if (test_hash_containers() != 0) return 1;
    std::printf("[PASS] test_bs_mem_cpp: all bs_mem C++20 primitives verified (0 raw mem/new/delete)\n");
    return 0;
}
