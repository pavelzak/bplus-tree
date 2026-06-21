#ifndef BPLUS_TREE_H
#define BPLUS_TREE_H

#include <vector>
#include <string>
#include <optional>
#include <functional>
#include <fstream>
#include <iostream>
#include <cstdint>
#include <algorithm>
#include <cassert>

// ============================================================
// BPlusTree<K, V>
//
// A B+ tree mapping keys of type K to values of type V.
// - All values live in leaf nodes; internal nodes store only routing keys.
// - Leaves are linked in a singly-linked list for fast range / sequential scans.
// - Nodes split on overflow and merge / borrow on underflow, bottom-up.
// - The tree grows / shrinks in height only at the root.
//
// Template params:
//   K = key type (must support < comparison)
//   V = value type
//
// Constructor arg `order` = max number of children per internal node.
//   max keys per node = order - 1
//   min keys per non-root node = ceil(order / 2) - 1
// ============================================================

template<typename K, typename V>
class BPlusTree {
public:
    explicit BPlusTree(size_t order = 4)
        : root_(nullptr), order_(order), count_(0)
    {
        // Minimum sensible order is 3 (2-key / 3-child minimum split)
        if (order_ < 3) order_ = 3;
    }

    ~BPlusTree() { destroy(root_); }

    BPlusTree(const BPlusTree&) = delete;
    BPlusTree& operator=(const BPlusTree&) = delete;

    // ---------- Core operations ----------

    // Insert or update a key→value mapping.
    void insert(const K& key, const V& value) {
        if (!root_) {
            root_ = new Node(true);
        }
        auto [split_key, new_right] = insert_rec(root_, key, value);
        if (new_right) {
            // Root split → create new root one level higher.
            Node* nr = new Node(false);
            nr->keys = { split_key.value() };
            nr->children = { root_, new_right };
            root_ = nr;
        }
    }

    // Remove a key. Returns true if the key existed.
    bool remove(const K& key) {
        if (!root_) return false;
        found_ = false;
        remove_rec(root_, key);
        if (!root_->is_leaf && root_->keys.empty()) {
            // Root collapsed — child becomes new root.
            Node* old = root_;
            root_ = root_->children[0];
            delete old;
        }
        return found_;
    }

    // Point lookup.
    std::optional<V> search(const K& key) const {
        Node* leaf = find_leaf(key);
        if (!leaf) return std::nullopt;
        auto it = std::lower_bound(leaf->keys.begin(), leaf->keys.end(), key);
        size_t pos = it - leaf->keys.begin();
        if (pos < leaf->keys.size() && leaf->keys[pos] == key)
            return leaf->values[pos];
        return std::nullopt;
    }

    bool contains(const K& key) const {
        return search(key).has_value();
    }

    // Range search: all pairs with keys in [low, high).  Uses leaf chain.
    std::vector<std::pair<K, V>> range_search(const K& low, const K& high) const {
        std::vector<std::pair<K, V>> result;
        if (!root_ || low >= high) return result;
        Node* leaf = find_leaf(low);
        while (leaf) {
            for (size_t i = 0; i < leaf->keys.size(); ++i) {
                if (leaf->keys[i] >= high) return result;
                if (leaf->keys[i] >= low)
                    result.emplace_back(leaf->keys[i], leaf->values[i]);
            }
            leaf = leaf->next;
        }
        return result;
    }

    // ---------- Utilities ----------

    bool   empty() const { return count_ == 0; }
    size_t size()  const { return count_; }
    size_t order() const { return order_; }

    void clear() {
        destroy(root_);
        root_  = nullptr;
        count_ = 0;
    }

    // Visit all key→value pairs in sorted order (walks the leaf chain).
    void for_each(const std::function<void(const K&, const V&)>& cb) const {
        if (!root_) return;
        Node* leaf = leftmost_leaf(root_);
        while (leaf) {
            for (size_t i = 0; i < leaf->keys.size(); ++i)
                cb(leaf->keys[i], leaf->values[i]);
            leaf = leaf->next;
        }
    }

    std::vector<K> keys_in_order() const {
        std::vector<K> result;
        result.reserve(count_);
        for_each([&result](const K& k, const V&) { result.push_back(k); });
        return result;
    }

    // ---------- Validation ----------
    // Returns true if the tree satisfies all B+ tree invariants.
    bool validate() const {
        if (!root_) return true;
        size_t leaf_depth = 0;
        return validate_rec(root_, 0, leaf_depth,
                            std::nullopt, std::nullopt);
    }

    // ---------- Serialization ----------
    // Binary format (string-oriented):
    //   uint64_t pair_count
    //   repeat pair_count times:
    //     uint32_t key_len, key bytes, uint32_t val_len, val bytes
    // Tree rebuilt by re-inserting; structure is deterministic.
    bool save(const std::string& path) const {
        if (count_ > UINT32_MAX) return false;
        std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;

        uint64_t n = count_;
        ofs.write(reinterpret_cast<const char*>(&n), sizeof(n));

        // Serialize keys/values as their string representation.
        for_each([&](const K& key, const V& val) {
            write_blob(ofs, to_string(key));
            write_blob(ofs, to_string(val));
        });
        return static_cast<bool>(ofs);
    }

    bool load(const std::string& path) {
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs) return false;

        uint64_t n = 0;
        ifs.read(reinterpret_cast<char*>(&n), sizeof(n));
        if (!ifs) return false;

        // Pre-flight: each pair needs at least 8 bytes (two empty length prefixes).
        std::streampos hdr = ifs.tellg();
        ifs.seekg(0, std::ios::end);
        std::streampos end = ifs.tellg();
        ifs.seekg(hdr, std::ios::beg);
        if (end < hdr) return false;
        if (static_cast<uint64_t>(end - hdr) < n * 8) return false;

        clear();
        for (uint64_t i = 0; i < n; ++i) {
            std::string ks, vs;
            if (!read_blob(ifs, ks) || !read_blob(ifs, vs)) {
                clear();
                return false;
            }
            insert(from_string<K>(ks), from_string<V>(vs));
        }
        return true;
    }

    // ---------- TEST HOOK ----------
    // Deliberately corrupts a leaf key to test that validate() catches it.
    // Finds the leftmost leaf and sets its first key to an out-of-bounds value.
    // Returns the original key, or nullopt if tree is empty.
    std::optional<K> __test_corrupt_leftmost_leaf(const K& bad_key) {
        Node* leaf = leftmost_leaf(root_);
        if (!leaf || leaf->keys.empty()) return std::nullopt;
        K old = leaf->keys[0];
        leaf->keys[0] = bad_key;
        return old;
    }

private:
    // --------------------------------------------------------
    // Node
    // --------------------------------------------------------
    struct Node {
        bool is_leaf;
        std::vector<K> keys;          // sorted
        std::vector<Node*> children;  // internal: children.size() == keys.size() + 1
        std::vector<V> values;        // leaf:    values.size() == keys.size()
        Node* next = nullptr;         // leaf:    next leaf in chain

        explicit Node(bool leaf) : is_leaf(leaf) {}
    };

    Node*  root_  = nullptr;
    size_t order_;
    size_t count_ = 0;
    bool   found_ = false;   // set by remove_rec

    // Capacity helpers
    size_t max_keys()  const { return order_ - 1; }
    size_t min_keys()  const { return (order_ + 1) / 2 - 1; }  // non-root

    // --------------------------------------------------------
    // Destruction
    // --------------------------------------------------------
    void destroy(Node* n) {
        if (!n) return;
        if (!n->is_leaf)
            for (Node* c : n->children) destroy(c);
        delete n;
    }

    // --------------------------------------------------------
    // Navigation
    // --------------------------------------------------------
    Node* find_leaf(const K& key) const {
        if (!root_) return nullptr;
        Node* cur = root_;
        while (!cur->is_leaf) {
            auto it = std::upper_bound(cur->keys.begin(), cur->keys.end(), key);
            size_t idx = it - cur->keys.begin();
            cur = cur->children[idx];
        }
        return cur;
    }

    Node* leftmost_leaf(Node* n) const {
        while (n && !n->is_leaf) n = n->children[0];
        return n;
    }

    // --------------------------------------------------------
    // Insert (recursive, bottom-up splitting)
    //
    // Returns {split_key, new_right_node} if *node* split,
    // or {nullopt, nullptr} if no split.
    // --------------------------------------------------------
    struct SplitResult {
        std::optional<K> key;
        Node* right = nullptr;
    };

    SplitResult insert_rec(Node* node, const K& key, const V& value) {
        if (node->is_leaf) {
            auto it = std::lower_bound(node->keys.begin(), node->keys.end(), key);
            size_t pos = it - node->keys.begin();
            if (pos < node->keys.size() && node->keys[pos] == key) {
                node->values[pos] = value;    // update
                return {};
            }
            node->keys.insert(it, key);
            node->values.insert(node->values.begin() + pos, value);
            count_++;

            if (node->keys.size() > max_keys())
                return split_leaf(node);
            return {};
        }

        // Internal node: recurse into appropriate child.
        auto it = std::upper_bound(node->keys.begin(), node->keys.end(), key);
        size_t idx = it - node->keys.begin();
        SplitResult sr = insert_rec(node->children[idx], key, value);

        if (sr.right) {
            // Child split — insert the promoted key + new right child.
            node->keys.insert(node->keys.begin() + idx, sr.key.value());
            node->children.insert(node->children.begin() + idx + 1, sr.right);

            if (node->keys.size() > max_keys())
                return split_internal(node);
        }
        return {};
    }

    // Leaf split: distribute keys/values evenly, maintain leaf chain.
    SplitResult split_leaf(Node* leaf) {
        size_t mid = leaf->keys.size() / 2;
        Node* right = new Node(true);
        right->keys.assign(leaf->keys.begin() + mid, leaf->keys.end());
        right->values.assign(leaf->values.begin() + mid, leaf->values.end());
        leaf->keys.resize(mid);
        leaf->values.resize(mid);
        right->next = leaf->next;
        leaf->next = right;
        return { right->keys.front(), right };
    }

    // Internal split: middle key is *moved up* (not copied to right child).
    SplitResult split_internal(Node* node) {
        size_t mid = node->keys.size() / 2;
        K up_key = node->keys[mid];
        Node* right = new Node(false);
        right->keys.assign(node->keys.begin() + mid + 1, node->keys.end());
        right->children.assign(node->children.begin() + mid + 1, node->children.end());
        node->keys.resize(mid);
        node->children.resize(mid + 1);
        return { up_key, right };
    }

    // --------------------------------------------------------
    // Remove (recursive, bottom-up rebalancing)
    // --------------------------------------------------------
    void remove_rec(Node* node, const K& key) {
        if (node->is_leaf) {
            auto it = std::lower_bound(node->keys.begin(), node->keys.end(), key);
            size_t pos = it - node->keys.begin();
            if (pos < node->keys.size() && node->keys[pos] == key) {
                node->keys.erase(it);
                node->values.erase(node->values.begin() + pos);
                count_--;
                found_ = true;
            }
            return;
        }

        // Internal: recurse into child.
        auto it = std::upper_bound(node->keys.begin(), node->keys.end(), key);
        size_t idx = it - node->keys.begin();
        Node* child = node->children[idx];
        remove_rec(child, key);

        // After recursion, fix separator keys so searches still route correctly.
        // In a B+ tree the separator between children[idx] and children[idx+1]
        // must be <= the smallest key reachable from children[idx+1].  After
        // deletion the first key of the left child's leaf subtree may have
        // changed; update the separator to the first key of the right child's
        // leftmost leaf.
        if (idx < node->keys.size()) {
            Node* rchild = node->children[idx + 1];
            Node* ll = leftmost_leaf(rchild);
            if (ll && !ll->keys.empty())
                node->keys[idx] = ll->keys.front();
        }

        // Fix underflow in child.
        if (child != root_ && child->keys.size() < min_keys())
            fix_underflow(node, idx);
    }

    // Rebalance child at parent->children[idx] after it underflowed.
    void fix_underflow(Node* parent, size_t idx) {
        Node* child = parent->children[idx];

        // --- Try borrow from left sibling ---
        if (idx > 0) {
            Node* left = parent->children[idx - 1];
            if (left->keys.size() > min_keys()) {
                if (child->is_leaf) {
                    child->keys.insert(child->keys.begin(), left->keys.back());
                    child->values.insert(child->values.begin(), left->values.back());
                    left->keys.pop_back();
                    left->values.pop_back();
                    parent->keys[idx - 1] = child->keys.front();
                } else {
                    // Bring separator down, push left's last key up.
                    child->keys.insert(child->keys.begin(), parent->keys[idx - 1]);
                    child->children.insert(child->children.begin(), left->children.back());
                    parent->keys[idx - 1] = left->keys.back();
                    left->keys.pop_back();
                    left->children.pop_back();
                }
                return;
            }
        }

        // --- Try borrow from right sibling ---
        if (idx < parent->children.size() - 1) {
            Node* right = parent->children[idx + 1];
            if (right->keys.size() > min_keys()) {
                if (child->is_leaf) {
                    child->keys.push_back(right->keys.front());
                    child->values.push_back(right->values.front());
                    right->keys.erase(right->keys.begin());
                    right->values.erase(right->values.begin());
                    parent->keys[idx] = right->keys.front();
                } else {
                    child->keys.push_back(parent->keys[idx]);
                    child->children.push_back(right->children.front());
                    parent->keys[idx] = right->keys.front();
                    right->keys.erase(right->keys.begin());
                    right->children.erase(right->children.begin());
                }
                return;
            }
        }

        // --- Must merge ---
        if (idx > 0) {
            // Merge child into left sibling.
            Node* left = parent->children[idx - 1];
            if (child->is_leaf) {
                left->keys.insert(left->keys.end(), child->keys.begin(), child->keys.end());
                left->values.insert(left->values.end(), child->values.begin(), child->values.end());
                left->next = child->next;
            } else {
                left->keys.push_back(parent->keys[idx - 1]);
                left->keys.insert(left->keys.end(), child->keys.begin(), child->keys.end());
                left->children.insert(left->children.end(), child->children.begin(), child->children.end());
            }
            delete child;
            parent->keys.erase(parent->keys.begin() + idx - 1);
            parent->children.erase(parent->children.begin() + idx);
        } else {
            // idx == 0: merge right sibling into child.
            Node* right = parent->children[idx + 1];
            if (child->is_leaf) {
                child->keys.insert(child->keys.end(), right->keys.begin(), right->keys.end());
                child->values.insert(child->values.end(), right->values.begin(), right->values.end());
                child->next = right->next;
            } else {
                child->keys.push_back(parent->keys[idx]);
                child->keys.insert(child->keys.end(), right->keys.begin(), right->keys.end());
                child->children.insert(child->children.end(), right->children.begin(), right->children.end());
            }
            delete right;
            parent->keys.erase(parent->keys.begin() + idx);
            parent->children.erase(parent->children.begin() + idx + 1);
        }
    }

    // --------------------------------------------------------
    // Validation
    // --------------------------------------------------------
    bool validate_rec(Node* n, size_t depth, size_t& leaf_depth,
                      std::optional<K> lo, std::optional<K> hi) const {
        // Keys sorted within node?
        for (size_t i = 1; i < n->keys.size(); ++i)
            if (!(n->keys[i - 1] < n->keys[i])) return false;

        // Keys must fall within the [lo, hi) bounds inherited from the parent.
        // Without this, validate() only checks local sortedness and would miss
        // keys that landed in the wrong subtree (global ordering violation).
        if (!n->keys.empty()) {
            if (lo && n->keys.front() < *lo) return false;
            if (hi && !(n->keys.back() < *hi)) return false;
        }

        if (n->is_leaf) {
            if (leaf_depth == 0) leaf_depth = depth;
            else if (depth != leaf_depth) return false;   // all leaves same depth

            if (n != root_) {
                if (n->keys.size() < min_keys() || n->keys.size() > max_keys())
                    return false;
            }
            if (n->values.size() != n->keys.size()) return false;
        } else {
            if (n != root_) {
                if (n->keys.size() < min_keys() || n->keys.size() > max_keys())
                    return false;
            }
            if (n->children.size() != n->keys.size() + 1) return false;

            for (size_t i = 0; i < n->children.size(); ++i) {
                std::optional<K> child_lo = (i > 0) ? std::optional<K>(n->keys[i - 1]) : lo;
                std::optional<K> child_hi = (i < n->keys.size()) ? std::optional<K>(n->keys[i]) : hi;

                if (child_lo && child_hi && !(*child_lo < *child_hi)) return false;
                if (!validate_rec(n->children[i], depth + 1, leaf_depth, child_lo, child_hi))
                    return false;
            }
        }
        return true;
    }

    // --------------------------------------------------------
    // Serialization helpers (string-oriented)
    // --------------------------------------------------------
    static void write_blob(std::ostream& os, const std::string& s) {
        uint32_t len = static_cast<uint32_t>(s.size());
        os.write(reinterpret_cast<const char*>(&len), sizeof(len));
        os.write(s.data(), s.size());
    }

    static bool read_blob(std::istream& is, std::string& s) {
        uint32_t len = 0;
        is.read(reinterpret_cast<char*>(&len), sizeof(len));
        if (!is || len > (1u << 28)) return false;
        s.resize(len);
        if (len > 0) is.read(&s[0], len);
        return static_cast<bool>(is);
    }

    // Default string conversion — works for std::string (identity) and
    // numeric types via std::to_string / stream operators.
    template<typename T>
    static std::string to_string(const T& v) {
        if constexpr (std::is_same_v<T, std::string>)
            return v;
        else
            return std::to_string(v);
    }

    template<typename T>
    static T from_string(const std::string& s) {
        if constexpr (std::is_same_v<T, std::string>)
            return s;
        else if constexpr (std::is_integral_v<T>)
            return static_cast<T>(std::stoll(s));
        else if constexpr (std::is_floating_point_v<T>)
            return static_cast<T>(std::stold(s));
        else
            return T{};
    }
};

#endif // BPLUS_TREE_H
