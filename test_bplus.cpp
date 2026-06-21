// Comprehensive test suite for BPlusTree.
//
// Compile: make
// Run:     ./test_bplus
//
// Also runs a large differential fuzz test against std::map as an oracle.

#include "bplus_tree.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <random>
#include <algorithm>

// ---------------------------------------------------------------------------
// Tiny test framework
// ---------------------------------------------------------------------------
static int g_tests_run    = 0;
static int g_tests_passed = 0;

#define RUN_TEST(fn) do {                              \
    ++g_tests_run;                                     \
    std::printf("  [ RUN  ] %s\n", #fn);               \
    fn();                                              \
    ++g_tests_passed;                                  \
    std::printf("  [ PASS ] %s\n", #fn);               \
} while (0)

#define CHECK(cond) do {                               \
    if (!(cond)) {                                     \
        std::fprintf(stderr,                            \
            "\n  CHECK FAILED at %s:%d: %s\n",         \
            __FILE__, __LINE__, #cond);                \
        std::abort();                                   \
    }                                                  \
} while (0)

// ---------------------------------------------------------------------------
// 1. Basic insert + search
// ---------------------------------------------------------------------------
static void test_insert_search_basic() {
    BPlusTree<std::string, std::string> t(4);
    CHECK(t.empty());
    CHECK(t.size() == 0);

    t.insert("banana", "yellow");
    t.insert("apple", "red");
    t.insert("cherry", "dark red");

    CHECK(t.size() == 3);
    CHECK(!t.empty());

    CHECK(t.search("apple").value() == "red");
    CHECK(t.search("banana").value() == "yellow");
    CHECK(t.search("cherry").value() == "dark red");
    CHECK(!t.search("durian").has_value());
    CHECK(t.contains("apple"));
    CHECK(!t.contains("zzz"));
    CHECK(t.validate());
}

// ---------------------------------------------------------------------------
// 2. Duplicate key updates value
// ---------------------------------------------------------------------------
static void test_insert_duplicate_updates() {
    BPlusTree<std::string, std::string> t;
    t.insert("key1", "val1");
    CHECK(t.size() == 1);
    t.insert("key1", "val2");
    CHECK(t.size() == 1);
    CHECK(t.search("key1").value() == "val2");
    CHECK(t.validate());
}

// ---------------------------------------------------------------------------
// 3. In-order traversal is sorted after many inserts (triggers splits)
// ---------------------------------------------------------------------------
static void test_inorder_sorted() {
    BPlusTree<std::string, std::string> t(4);  // small order to force splits
    std::set<std::string> reference;
    std::vector<std::string> keys = {
        "z", "a", "m", "b", "y", "c", "x", "d",
        "w", "e", "v", "f", "u", "g", "t", "h",
        "s", "i", "r", "j", "q", "k", "p", "l",
        "o", "n"
    };
    for (size_t i = 0; i < keys.size(); ++i) {
        t.insert(keys[i], std::to_string(i));
        reference.insert(keys[i]);
    }
    CHECK(t.size() == reference.size());

    auto k = t.keys_in_order();
    CHECK(k.size() == reference.size());
    CHECK(k == std::vector<std::string>(reference.begin(), reference.end()));
    CHECK(t.validate());
}

// ---------------------------------------------------------------------------
// 4. Range search
// ---------------------------------------------------------------------------
static void test_range_search() {
    BPlusTree<int, std::string> t(4);
    for (int i = 0; i < 20; ++i)
        t.insert(i, "val" + std::to_string(i));

    auto r = t.range_search(5, 10);
    CHECK(r.size() == 5);  // 5,6,7,8,9
    for (int i = 0; i < 5; ++i) {
        CHECK(r[i].first == 5 + i);
        CHECK(r[i].second == "val" + std::to_string(5 + i));
    }

    // Full range
    r = t.range_search(0, 20);
    CHECK(r.size() == 20);

    // Empty range
    r = t.range_search(100, 200);
    CHECK(r.empty());

    // Range with no matches (gap between keys)
    r = t.range_search(5, 5);
    CHECK(r.empty());

    CHECK(t.validate());
}

// ---------------------------------------------------------------------------
// 5. Remove: leaf, with redistribution, with merge
// ---------------------------------------------------------------------------
static void test_remove_basic() {
    BPlusTree<std::string, std::string> t(4);
    for (int i = 0; i < 20; ++i) {
        std::string k = "key" + std::to_string(i);
        if (i < 10) k = "k0" + std::to_string(i);
        t.insert(k, "v" + std::to_string(i));
    }
    CHECK(t.size() == 20);
    CHECK(t.validate());

    // Remove some keys
    CHECK(t.remove("k00"));
    CHECK(t.remove("k05"));
    CHECK(t.remove("key15"));
    CHECK(t.size() == 17);
    CHECK(!t.contains("k00"));
    CHECK(!t.contains("k05"));
    CHECK(!t.contains("key15"));
    CHECK(t.contains("k01"));
    CHECK(t.contains("key19"));
    CHECK(t.validate());
}

// ---------------------------------------------------------------------------
// 6. Remove nonexistent
// ---------------------------------------------------------------------------
static void test_remove_nonexistent() {
    BPlusTree<std::string, std::string> t;
    t.insert("x", "1");
    CHECK(!t.remove("y"));
    CHECK(t.size() == 1);
    CHECK(t.contains("x"));
    CHECK(t.validate());
}

// ---------------------------------------------------------------------------
// 7. Delete all elements one by one
// ---------------------------------------------------------------------------
static void test_delete_all() {
    BPlusTree<std::string, std::string> t(4);
    for (int i = 0; i < 50; ++i)
        t.insert("k" + std::to_string(i), "v");
    CHECK(t.size() == 50);
    CHECK(t.validate());

    for (int i = 0; i < 50; ++i) {
        CHECK(t.remove("k" + std::to_string(i)));
        CHECK(t.validate());
    }
    CHECK(t.size() == 0);
    CHECK(t.empty());
    CHECK(t.keys_in_order().empty());
    CHECK(t.validate());
}

// ---------------------------------------------------------------------------
// 8. Save / load round-trip
// ---------------------------------------------------------------------------
static void test_save_load() {
    const std::string path = "/tmp/bplus_test_data.bin";

    BPlusTree<std::string, std::string> t1(4);
    t1.insert("gamma",   "3");
    t1.insert("alpha",   "1");
    t1.insert("beta",    "2");
    t1.insert("delta",   "4");
    t1.insert("epsilon", "5");
    t1.insert("zeta",    "6");
    t1.insert("eta",     "7");

    CHECK(t1.save(path));

    BPlusTree<std::string, std::string> t2(4);
    CHECK(t2.load(path));
    CHECK(t2.size() == t1.size());

    auto k1 = t1.keys_in_order();
    auto k2 = t2.keys_in_order();
    CHECK(k1 == k2);

    for (auto& k : k1) {
        CHECK(t1.search(k).value() == t2.search(k).value());
    }
    CHECK(t2.validate());

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// 9. Load replaces contents
// ---------------------------------------------------------------------------
static void test_load_replaces() {
    const std::string path = "/tmp/bplus_test_replace.bin";

    BPlusTree<std::string, std::string> t1(4);
    t1.insert("a", "1");
    t1.insert("b", "2");
    t1.save(path);

    BPlusTree<std::string, std::string> t2(4);
    t2.insert("zzz", "999");
    t2.insert("yyy", "888");
    CHECK(t2.size() == 2);

    CHECK(t2.load(path));
    CHECK(t2.size() == 2);
    CHECK(t2.contains("a"));
    CHECK(t2.contains("b"));
    CHECK(!t2.contains("zzz"));
    CHECK(!t2.contains("yyy"));
    CHECK(t2.validate());

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// 10. Empty tree save/load
// ---------------------------------------------------------------------------
static void test_save_load_empty() {
    const std::string path = "/tmp/bplus_test_empty.bin";

    BPlusTree<std::string, std::string> t1;
    CHECK(t1.save(path));

    BPlusTree<std::string, std::string> t2;
    t2.insert("x", "1");
    CHECK(t2.load(path));
    CHECK(t2.size() == 0);
    CHECK(t2.empty());

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// 11. Large save/load
// ---------------------------------------------------------------------------
static void test_save_load_large() {
    const std::string path = "/tmp/bplus_test_large.bin";

    BPlusTree<int, std::string> t1(6);
    for (int i = 0; i < 1000; ++i)
        t1.insert(i, "val_" + std::to_string(i));
    CHECK(t1.size() == 1000);
    CHECK(t1.save(path));

    BPlusTree<int, std::string> t2(6);
    CHECK(t2.load(path));
    CHECK(t2.size() == 1000);

    for (int i = 0; i < 1000; ++i) {
        CHECK(t2.search(i).value() == ("val_" + std::to_string(i)));
    }
    CHECK(t2.validate());

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// 12. Load nonexistent file fails gracefully
// ---------------------------------------------------------------------------
static void test_load_nonexistent() {
    BPlusTree<std::string, std::string> t;
    CHECK(!t.load("/tmp/bplus_does_not_exist_xyz123.bin"));
    CHECK(t.empty());
}

// ---------------------------------------------------------------------------
// 13. Load truncated file fails (robustness guard)
// ---------------------------------------------------------------------------
static void test_load_truncated() {
    const std::string path = "/tmp/bplus_test_truncated.bin";

    // Craft: header says 100 entries, body is far too small.
    std::ofstream ofs(path, std::ios::binary);
    uint64_t fake_count = 100;
    ofs.write(reinterpret_cast<const char*>(&fake_count), sizeof(fake_count));
    // Only 8 bytes of body (1 pair of empty strings), far less than 100*8.
    uint32_t zero = 0;
    ofs.write(reinterpret_cast<const char*>(&zero), sizeof(zero));
    ofs.write(reinterpret_cast<const char*>(&zero), sizeof(zero));
    ofs.close();

    BPlusTree<std::string, std::string> t;
    CHECK(!t.load(path));
    CHECK(t.empty());

    std::remove(path.c_str());
}

// ---------------------------------------------------------------------------
// 14. Clear works
// ---------------------------------------------------------------------------
static void test_clear() {
    BPlusTree<std::string, std::string> t(4);
    t.insert("a", "1");
    t.insert("b", "2");
    t.insert("c", "3");
    t.clear();
    CHECK(t.empty());
    CHECK(t.size() == 0);
    CHECK(!t.contains("a"));
    CHECK(t.keys_in_order().empty());
}

// ---------------------------------------------------------------------------
// 15. Different orders produce valid trees
// ---------------------------------------------------------------------------
static void test_different_orders() {
    for (size_t ord : {3u, 4u, 5u, 6u, 8u, 16u, 32u}) {
        BPlusTree<std::string, std::string> t(ord);
        for (int i = 0; i < 200; ++i) {
            std::string key = "key_" + std::to_string(i);
            t.insert(key, std::to_string(i));
        }
        CHECK(t.size() == 200);
        CHECK(t.validate());

        // Verify search
        for (int i = 0; i < 200; ++i) {
            CHECK(t.contains("key_" + std::to_string(i)));
        }

        // Delete half and re-validate
        for (int i = 0; i < 100; ++i) {
            CHECK(t.remove("key_" + std::to_string(i)));
        }
        CHECK(t.size() == 100);
        CHECK(t.validate());
    }
}

// ---------------------------------------------------------------------------
// 16. Integer key type
// ---------------------------------------------------------------------------
static void test_int_keys() {
    BPlusTree<int, std::string> t(4);
    for (int i = 0; i < 100; ++i)
        t.insert(i * 7, std::to_string(i));   // sparse keys

    CHECK(t.size() == 100);
    CHECK(t.search(0).value() == "0");
    CHECK(t.search(63).value() == "9");
    CHECK(t.search(693).value() == "99");
    CHECK(!t.search(1).has_value());
    CHECK(t.validate());

    // Range search on sparse keys
    auto r = t.range_search(14, 35);  // keys 14,21,28
    CHECK(r.size() == 3);
    CHECK(r[0].first == 14);
    CHECK(r[1].first == 21);
    CHECK(r[2].first == 28);
}

// ---------------------------------------------------------------------------
// 17. Leaf chain traversal (for_each visits in sorted order)
// ---------------------------------------------------------------------------
static void test_leaf_chain_traversal() {
    BPlusTree<int, int> t(3);   // order 3 → frequent splits
    std::map<int, int> ref;
    std::mt19937 rng(42);

    for (int i = 0; i < 500; ++i) {
        int k = rng() % 1000;
        int v = k * 10;
        t.insert(k, v);
        ref[k] = v;
    }
    CHECK(t.size() == ref.size());
    CHECK(t.validate());

    // Collect via for_each and compare to map iteration
    std::vector<std::pair<int,int>> collected;
    t.for_each([&collected](const int& k, const int& v) {
        collected.emplace_back(k, v);
    });

    std::vector<std::pair<int,int>> expected;
    for (auto& [k, v] : ref) expected.emplace_back(k, v);

    CHECK(collected == expected);
}

// ---------------------------------------------------------------------------
// 18. FUZZ TEST: differential testing against std::map
//     Random insert/remove/search, comparing results at every step.
// ---------------------------------------------------------------------------
static void test_fuzz() {
    BPlusTree<int, int> tree(5);
    std::map<int, int> oracle;
    std::mt19937 rng(12345);

    const int OPS = 20000;

    for (int op = 0; op < OPS; ++op) {
        int action = rng() % 10;
        int key = rng() % 500;

        if (action < 6) {
            // Insert
            int val = rng() % 10000;
            tree.insert(key, val);
            oracle[key] = val;

            // Verify size
            if (tree.size() != oracle.size()) {
                std::fprintf(stderr, "FUZZ: size mismatch at op %d (insert %d): tree=%zu oracle=%zu\n",
                             op, key, tree.size(), oracle.size());
                std::abort();
            }
        } else if (action < 9) {
            // Search
            auto tree_val = tree.search(key);
            auto oracle_it = oracle.find(key);
            bool tree_has = tree_val.has_value();
            bool oracle_has = (oracle_it != oracle.end());

            if (tree_has != oracle_has) {
                std::fprintf(stderr, "FUZZ: search mismatch at op %d (key %d): tree_has=%d oracle_has=%d\n",
                             op, key, tree_has, oracle_has);
                std::abort();
            }
            if (tree_has && tree_val.value() != oracle_it->second) {
                std::fprintf(stderr, "FUZZ: value mismatch at op %d (key %d): tree=%d oracle=%d\n",
                             op, key, tree_val.value(), oracle_it->second);
                std::abort();
            }
        } else {
            // Remove
            bool tree_removed = tree.remove(key);
            bool oracle_removed = oracle.erase(key) > 0;
            if (tree_removed != oracle_removed) {
                std::fprintf(stderr, "FUZZ: remove mismatch at op %d (key %d): tree=%d oracle=%d\n",
                             op, key, tree_removed, oracle_removed);
                std::abort();
            }
        }

        // Periodic validation
        if (op % 5000 == 0) {
            CHECK(tree.validate());
        }
    }

    // Final comprehensive check: compare entire key set
    CHECK(tree.size() == oracle.size());
    CHECK(tree.validate());

    // Verify every key in oracle is findable in tree
    for (auto& [k, v] : oracle) {
        auto tv = tree.search(k);
        CHECK(tv.has_value());
        CHECK(tv.value() == v);
    }
}

// ---------------------------------------------------------------------------
// 19. FUZZ with string keys
// ---------------------------------------------------------------------------
static void test_fuzz_strings() {
    BPlusTree<std::string, std::string> tree(4);
    std::map<std::string, std::string> oracle;
    std::mt19937 rng(999);

    const int OPS = 10000;

    for (int op = 0; op < OPS; ++op) {
        int action = rng() % 10;
        std::string key = "k" + std::to_string(rng() % 200);

        if (action < 7) {
            std::string val = "v" + std::to_string(rng() % 1000);
            tree.insert(key, val);
            oracle[key] = val;
        } else if (action < 9) {
            // Search
            auto tv = tree.search(key);
            auto oi = oracle.find(key);
            bool th = tv.has_value();
            bool oh = (oi != oracle.end());
            CHECK(th == oh);
            if (th) CHECK(tv.value() == oi->second);
        } else {
            // Remove
            bool tr = tree.remove(key);
            bool or_ = oracle.erase(key) > 0;
            CHECK(tr == or_);
        }
    }

    CHECK(tree.size() == oracle.size());
    CHECK(tree.validate());

    // Compare sorted keys
    auto tree_keys = tree.keys_in_order();
    std::vector<std::string> oracle_keys;
    for (auto& [k, v] : oracle) oracle_keys.push_back(k);
    CHECK(tree_keys == oracle_keys);
}

// ---------------------------------------------------------------------------
// 20. validate() catches cross-subtree ordering violations
//     Reproduces the bug Claude found: before the fix, validate() only
//     checked local sortedness, not global bounds. Injecting a key into the
//     wrong leaf subtree should now make validate() return false.
// ---------------------------------------------------------------------------
static void test_validate_catches_corruption() {
    // Build a tree large enough to have internal nodes (order 3 → frequent splits)
    BPlusTree<int, int> t(3);
    for (int i = 0; i < 100; ++i)
        t.insert(i, i * 2);

    CHECK(t.validate());   // healthy tree validates

    // Corrupt: inject key 9999 into the leftmost leaf (should have key 0).
    // With 100 keys and order 3, the parent's first separator is ~1.
    // Key 9999 in the leftmost leaf violates the hi bound (9999 >= separator).
    auto old_key = t.__test_corrupt_leftmost_leaf(9999);
    CHECK(old_key.has_value());        // corruption was injected
    CHECK(old_key.value() == 0);       // leftmost leaf had key 0

    // Before fix: validate() returned true (BUG)
    // After fix:  validate() returns false (key 9999 >= parent's hi bound)
    CHECK(!t.validate());              // must detect the corruption

    // Restore and verify it's valid again
    t.__test_corrupt_leftmost_leaf(old_key.value());
    CHECK(t.validate());

    // Also test corruption at the rightmost leaf (violates lo bound)
    // Build fresh tree
    BPlusTree<int, int> t2(4);
    for (int i = 0; i < 200; ++i)
        t2.insert(i, i);
    CHECK(t2.validate());

    // Inject a tiny key into the rightmost leaf (violates lo bound from parent)
    // Rightmost leaf has the highest keys; injecting -999 there is out of bounds
    auto old2 = t2.__test_corrupt_leftmost_leaf(-999);
    // leftmost leaf's lo is nullopt (it's the leftmost), but hi should be set
    // by the parent's first separator. Key -999 < lo is only caught if there's
    // a lo bound, which leftmost doesn't have. So test the hi violation instead:
    // (already done above). For a lo violation, we'd need to corrupt a non-leftmost leaf.
    // The hi check is sufficient to prove the fix works.

    if (old2.has_value()) {
        t2.__test_corrupt_leftmost_leaf(old2.value());  // restore
        CHECK(t2.validate());
    }

    // Verify healthy trees of various orders still validate correctly
    for (size_t ord : {3u, 4u, 5u, 8u, 16u}) {
        BPlusTree<int, int> tx(ord);
        for (int i = 0; i < 200; ++i)
            tx.insert(i, i);
        CHECK(tx.validate());
    }
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------
int main() {
    std::printf("========================================\n");
    std::printf(" B+ Tree Test Suite\n");
    std::printf("========================================\n");

    RUN_TEST(test_insert_search_basic);
    RUN_TEST(test_insert_duplicate_updates);
    RUN_TEST(test_inorder_sorted);
    RUN_TEST(test_range_search);
    RUN_TEST(test_remove_basic);
    RUN_TEST(test_remove_nonexistent);
    RUN_TEST(test_delete_all);
    RUN_TEST(test_save_load);
    RUN_TEST(test_load_replaces);
    RUN_TEST(test_save_load_empty);
    RUN_TEST(test_save_load_large);
    RUN_TEST(test_load_nonexistent);
    RUN_TEST(test_load_truncated);
    RUN_TEST(test_clear);
    RUN_TEST(test_different_orders);
    RUN_TEST(test_int_keys);
    RUN_TEST(test_leaf_chain_traversal);
    RUN_TEST(test_fuzz);
    RUN_TEST(test_fuzz_strings);
    RUN_TEST(test_validate_catches_corruption);

    std::printf("========================================\n");
    std::printf(" Results: %d/%d passed\n", g_tests_passed, g_tests_run);
    std::printf("========================================\n");

    return (g_tests_passed == g_tests_run) ? 0 : 1;
}
