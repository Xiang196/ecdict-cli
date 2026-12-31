#include <cstdio>
#include <readline/history.h>
#include <readline/readline.h>
#include <sqlite3.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <clocale>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "kaikki.hpp"
#include "style.hpp"

namespace fs = std::filesystem;

// ---------------- Data Structures ----------------

struct Entry {
    std::string word;
    std::string sw;
    std::string phonetic;
    std::string definition;
    std::string translation;
    std::string pos;
    int collins = 0;
    int oxford = 0;
    std::string tag;
    int bnc = 0;
    int frq = 0;
    std::string exchange;
};

struct Config {
    std::string db_path;
    std::string kaikki_db_path;
    bool show_en = true;
    bool show_all = false;
    bool show_etym = true;
    bool search_mode = false;
    bool interactive = false;
    bool no_lemma = false;
    bool no_color = false;
    int limit = 10;
    std::vector<std::string> words;
};

class KaikkiLoader {
public:
    explicit KaikkiLoader(std::string path) : path_(std::move(path)) {}

    const KaikkiDB* get() {
        if (!attempted_) {
            attempted_ = true;
            if (!path_.empty() && fs::exists(path_)) {
                try {
                    db_ = std::make_unique<KaikkiDB>(path_);
                } catch (const std::exception& ex) {
                    error_ = ex.what();
                }
            }
        }
        return db_.get();
    }

    bool warn_if_unavailable(const Style& st) {
        if (!attempted_ || db_ || warned_) return false;
        warned_ = true;
        if (!error_.empty()) {
            std::cerr << st.yellow() << "提示: " << error_ << "，已回退到 ECDICT 简版英英释义。" << st.reset() << "\n";
        }
        return true;
    }

private:
    std::string path_;
    bool attempted_ = false;
    bool warned_ = false;
    std::unique_ptr<KaikkiDB> db_;
    std::string error_;
};

// ---------------- String Utilities ----------------

std::string trim(std::string_view s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return std::string(s.substr(start, end - start));
}

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

// ECDICT stripped word: lowercase ASCII alphanumeric only.
std::string strip_word(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    return out;
}

std::vector<std::string> split(std::string_view s, char delim) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= s.size()) {
        size_t pos = s.find(delim, start);
        if (pos == std::string_view::npos) {
            parts.emplace_back(s.substr(start));
            break;
        }
        parts.emplace_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

// Compute exclusive upper bound string for SQLite prefix range [prefix, upper).
std::optional<std::string> prefix_upper_bound(const std::string& prefix) {
    if (prefix.empty()) return std::nullopt;
    std::string upper = prefix;
    while (!upper.empty()) {
        unsigned char c = static_cast<unsigned char>(upper.back());
        if (c < 0x7E) {
            upper.back() = static_cast<char>(c + 1);
            return upper;
        }
        upper.pop_back();
    }
    return std::nullopt;
}

// Damerau-Levenshtein distance (OSA) for ASCII lowercase strings.
int damerau_levenshtein(std::string_view a, std::string_view b) {
    const size_t n = a.size();
    const size_t m = b.size();
    if (n == 0) return static_cast<int>(m);
    if (m == 0) return static_cast<int>(n);

    std::vector<int> prev2(m + 1, 0), prev1(m + 1, 0), curr(m + 1, 0);
    for (size_t j = 0; j <= m; ++j) prev1[j] = static_cast<int>(j);

    for (size_t i = 1; i <= n; ++i) {
        curr[0] = static_cast<int>(i);
        for (size_t j = 1; j <= m; ++j) {
            int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            int del = prev1[j] + 1;
            int ins = curr[j - 1] + 1;
            int sub = prev1[j - 1] + cost;
            int val = std::min({del, ins, sub});
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) {
                val = std::min(val, prev2[j - 2] + 1);
            }
            curr[j] = val;
        }
        prev2.swap(prev1);
        prev1.swap(curr);
    }
    return prev1[m];
}

// Priority score for ranking entries (lower is more common / higher priority).
int frequency_rank(const Entry& e) {
    int rank = 1'000'000;
    if (e.frq > 0) rank = std::min(rank, e.frq);
    if (e.bnc > 0) rank = std::min(rank, e.bnc);
    if (e.oxford > 0) rank -= 50'000;
    if (e.collins > 0) rank -= e.collins * 15'000;
    if (!e.tag.empty()) rank -= 10'000;
    if (e.translation.empty()) rank += 500'000;
    return rank;
}

std::string one_line_summary(const std::string& text, size_t max_bytes = 96) {
    std::string out;
    bool last_space = false;
    for (char c : text) {
        if (c == '\n' || c == '\r') {
            if (!out.empty() && !last_space) {
                out += "; ";
                last_space = true;
            }
        } else if (c == ' ' || c == '\t') {
            if (!last_space && !out.empty()) {
                out.push_back(' ');
                last_space = true;
            }
        } else {
            out.push_back(c);
            last_space = false;
        }
        if (out.size() >= max_bytes) {
            // Avoid splitting UTF-8 multi-byte character.
            while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) {
                out.pop_back();
            }
            if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80) != 0) {
                out.pop_back();
            }
            out += "...";
            break;
        }
    }
    return trim(out);
}

// ---------------- SQLite Wrapper ----------------

class DictionaryDB {
public:
    explicit DictionaryDB(const std::string& path) {
        if (!fs::exists(path)) {
            throw std::runtime_error(
                "未找到词库 " + path +
                "\n提示: 请先运行 make install-db（或 ./scripts/install_db.sh）一键下载安装词库，"
                "或通过 --db / ECDICT_DB 指定已有 stardict.db 路径。");
        }
        int rc = sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr);
        if (rc != SQLITE_OK) {
            std::string err = db_ ? sqlite3_errmsg(db_) : "out of memory";
            if (db_) {
                sqlite3_close(db_);
                db_ = nullptr;
            }
            throw std::runtime_error("无法打开词库 " + path + ": " + err);
        }
        prepare_statements();
    }

    ~DictionaryDB() {
        sqlite3_finalize(stmt_word_);
        sqlite3_finalize(stmt_sw_);
        sqlite3_finalize(stmt_prefix_);
        if (db_) sqlite3_close(db_);
    }

    DictionaryDB(const DictionaryDB&) = delete;
    DictionaryDB& operator=(const DictionaryDB&) = delete;

    std::optional<Entry> lookup_exact(const std::string& word) const {
        sqlite3_reset(stmt_word_);
        sqlite3_clear_bindings(stmt_word_);
        sqlite3_bind_text(stmt_word_, 1, word.c_str(), static_cast<int>(word.size()), SQLITE_TRANSIENT);

        std::vector<Entry> rows;
        while (sqlite3_step(stmt_word_) == SQLITE_ROW) {
            rows.push_back(read_entry(stmt_word_));
        }
        if (rows.empty()) return std::nullopt;
        // Prefer exact case match if multiple exist, else highest frequency.
        for (const auto& r : rows) {
            if (r.word == word) return r;
        }
        std::sort(rows.begin(), rows.end(), [](const Entry& a, const Entry& b) {
            return frequency_rank(a) < frequency_rank(b);
        });
        return rows.front();
    }

    std::vector<Entry> lookup_sw(const std::string& sw) const {
        std::vector<Entry> rows;
        if (sw.empty()) return rows;
        sqlite3_reset(stmt_sw_);
        sqlite3_clear_bindings(stmt_sw_);
        sqlite3_bind_text(stmt_sw_, 1, sw.c_str(), static_cast<int>(sw.size()), SQLITE_TRANSIENT);
        while (sqlite3_step(stmt_sw_) == SQLITE_ROW) {
            rows.push_back(read_entry(stmt_sw_));
        }
        std::sort(rows.begin(), rows.end(), [](const Entry& a, const Entry& b) {
            return frequency_rank(a) < frequency_rank(b);
        });
        return rows;
    }

    std::vector<Entry> prefix_search(const std::string& query, int limit) const {
        std::string sw = strip_word(query);
        if (sw.empty()) return {};
        auto upper = prefix_upper_bound(sw);
        if (!upper) return {};

        constexpr int kScanCap = 20000;
        sqlite3_reset(stmt_prefix_);
        sqlite3_clear_bindings(stmt_prefix_);
        sqlite3_bind_text(stmt_prefix_, 1, sw.c_str(), static_cast<int>(sw.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt_prefix_, 2, upper->c_str(), static_cast<int>(upper->size()), SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt_prefix_, 3, kScanCap);

        std::string q_lower = to_lower_ascii(query);
        std::vector<Entry> frequent;
        std::vector<Entry> fallback;
        fallback.reserve(static_cast<size_t>(limit * 2));

        while (sqlite3_step(stmt_prefix_) == SQLITE_ROW) {
            Entry e = read_entry(stmt_prefix_);
            if (e.translation.empty() && e.definition.empty()) continue;

            bool is_exact = (to_lower_ascii(e.word) == q_lower);
            bool is_common = is_exact || e.bnc > 0 || e.frq > 0 || e.collins > 0 || e.oxford > 0 || !e.tag.empty();
            if (is_common) {
                frequent.push_back(std::move(e));
            } else if (static_cast<int>(fallback.size()) < limit * 2) {
                fallback.push_back(std::move(e));
            }
        }

        std::vector<Entry>& rows = frequent;
        if (static_cast<int>(rows.size()) < limit) {
            for (auto& e : fallback) rows.push_back(std::move(e));
        }

        std::sort(rows.begin(), rows.end(), [&](const Entry& a, const Entry& b) {
            bool a_exact = (to_lower_ascii(a.word) == q_lower);
            bool b_exact = (to_lower_ascii(b.word) == q_lower);
            if (a_exact != b_exact) return a_exact > b_exact;

            int ra = frequency_rank(a);
            int rb = frequency_rank(b);
            if (ra != rb) return ra < rb;
            return a.word.size() < b.word.size();
        });

        if (static_cast<int>(rows.size()) > limit) {
            rows.resize(static_cast<size_t>(limit));
        }
        return rows;
    }

    std::vector<Entry> suggest(const std::string& query, int limit) const {
        std::string sw = strip_word(query);
        if (sw.empty()) return {};

        struct Candidate {
            Entry entry;
            int dist;
            int rank;
        };

        std::unordered_set<std::string> seen_words;
        std::vector<Candidate> candidates;

        auto add_entry = [&](Entry&& e) {
            std::string key = to_lower_ascii(e.word);
            if (!seen_words.insert(key).second) return;
            if (e.translation.empty() && e.definition.empty()) return;
            int dist = damerau_levenshtein(sw, e.sw);
            int max_dist = (sw.size() <= 4) ? 1 : (sw.size() <= 8 ? 2 : 3);
            if (dist <= max_dist) {
                int r = frequency_rank(e);
                candidates.push_back({std::move(e), dist, r});
            }
        };

        // 1) All 1-edit Damerau-Levenshtein variants queried directly on indexed `sw`.
        if (sw.size() <= 24) {
            std::unordered_set<std::string> variants;
            variants.reserve(sw.size() * 54 + 32);

            // Deletions
            for (size_t i = 0; i < sw.size(); ++i) {
                std::string v = sw.substr(0, i) + sw.substr(i + 1);
                if (!v.empty()) variants.insert(std::move(v));
            }
            // Adjacent transpositions
            for (size_t i = 0; i + 1 < sw.size(); ++i) {
                if (sw[i] != sw[i + 1]) {
                    std::string v = sw;
                    std::swap(v[i], v[i + 1]);
                    variants.insert(std::move(v));
                }
            }
            // Substitutions
            for (size_t i = 0; i < sw.size(); ++i) {
                for (char c = 'a'; c <= 'z'; ++c) {
                    if (c == sw[i]) continue;
                    std::string v = sw;
                    v[i] = c;
                    variants.insert(std::move(v));
                }
            }
            // Insertions
            for (size_t i = 0; i <= sw.size(); ++i) {
                for (char c = 'a'; c <= 'z'; ++c) {
                    std::string v;
                    v.reserve(sw.size() + 1);
                    v.append(sw, 0, i);
                    v.push_back(c);
                    v.append(sw, i, std::string::npos);
                    variants.insert(std::move(v));
                }
            }

            for (const auto& v : variants) {
                auto rows = lookup_sw(v);
                for (auto& r : rows) {
                    add_entry(std::move(r));
                }
            }
        }

        // 2) Shrinking-prefix scan for distance >= 2 typos or prefix completions.
        if (static_cast<int>(candidates.size()) < limit && sw.size() >= 3) {
            for (size_t plen = sw.size(); plen >= 3; --plen) {
                std::string p = sw.substr(0, plen);
                auto upper = prefix_upper_bound(p);
                if (!upper) continue;

                sqlite3_reset(stmt_prefix_);
                sqlite3_clear_bindings(stmt_prefix_);
                sqlite3_bind_text(stmt_prefix_, 1, p.c_str(), static_cast<int>(p.size()), SQLITE_TRANSIENT);
                sqlite3_bind_text(stmt_prefix_, 2, upper->c_str(), static_cast<int>(upper->size()), SQLITE_TRANSIENT);
                sqlite3_bind_int(stmt_prefix_, 3, 600);

                int count = 0;
                while (sqlite3_step(stmt_prefix_) == SQLITE_ROW) {
                    ++count;
                    add_entry(read_entry(stmt_prefix_));
                }
                if (static_cast<int>(candidates.size()) >= limit * 2 || count >= 300) {
                    break;
                }
            }
        }

        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
            if (a.dist != b.dist) return a.dist < b.dist;
            if (a.rank != b.rank) return a.rank < b.rank;
            return a.entry.word < b.entry.word;
        });

        std::vector<Entry> result;
        result.reserve(static_cast<size_t>(limit));
        for (size_t i = 0; i < candidates.size() && static_cast<int>(result.size()) < limit; ++i) {
            result.push_back(std::move(candidates[i].entry));
        }
        return result;
    }

private:
    static std::string col_text(sqlite3_stmt* stmt, int col) {
        const unsigned char* txt = sqlite3_column_text(stmt, col);
        if (!txt) return {};
        return reinterpret_cast<const char*>(txt);
    }

    static int col_int(sqlite3_stmt* stmt, int col) {
        if (sqlite3_column_type(stmt, col) == SQLITE_NULL) return 0;
        return sqlite3_column_int(stmt, col);
    }

    static Entry read_entry(sqlite3_stmt* stmt) {
        Entry e;
        e.word        = col_text(stmt, 0);
        e.sw          = col_text(stmt, 1);
        e.phonetic    = col_text(stmt, 2);
        e.definition  = col_text(stmt, 3);
        e.translation = col_text(stmt, 4);
        e.pos         = col_text(stmt, 5);
        e.collins     = col_int(stmt, 6);
        e.oxford      = col_int(stmt, 7);
        e.tag         = col_text(stmt, 8);
        e.bnc         = col_int(stmt, 9);
        e.frq         = col_int(stmt, 10);
        e.exchange    = col_text(stmt, 11);
        return e;
    }

    void prepare_statements() {
        const char* cols =
            "SELECT word, sw, phonetic, definition, translation, pos, "
            "collins, oxford, tag, bnc, frq, exchange FROM stardict ";

        std::string sql_word   = std::string(cols) + "WHERE word = ?1 LIMIT 5;";
        std::string sql_sw     = std::string(cols) + "WHERE sw = ?1 LIMIT 10;";
        std::string sql_prefix = std::string(cols) + "WHERE sw >= ?1 AND sw < ?2 LIMIT ?3;";

        if (sqlite3_prepare_v2(db_, sql_word.c_str(), -1, &stmt_word_, nullptr) != SQLITE_OK ||
            sqlite3_prepare_v2(db_, sql_sw.c_str(), -1, &stmt_sw_, nullptr) != SQLITE_OK ||
            sqlite3_prepare_v2(db_, sql_prefix.c_str(), -1, &stmt_prefix_, nullptr) != SQLITE_OK) {
            throw std::runtime_error(std::string("SQL 预处理失败: ") + sqlite3_errmsg(db_));
        }
    }

    sqlite3* db_ = nullptr;
    sqlite3_stmt* stmt_word_ = nullptr;
    sqlite3_stmt* stmt_sw_ = nullptr;
    sqlite3_stmt* stmt_prefix_ = nullptr;
};

// ---------------- Rendering ----------------

std::string format_tag_name(std::string_view tag) {
    if (tag == "zk") return "中考";
    if (tag == "gk") return "高考";
    if (tag == "cet4") return "CET4";
    if (tag == "cet6") return "CET6";
    if (tag == "ky") return "考研";
    if (tag == "toefl") return "托福";
    if (tag == "ielts") return "雅思";
    if (tag == "gre") return "GRE";
    return std::string(tag);
}

std::string format_exchange_key(std::string_view k) {
    if (k == "p") return "过去式";
    if (k == "d") return "过去分词";
    if (k == "i") return "现在分词";
    if (k == "3") return "第三人称单数";
    if (k == "r") return "比较级";
    if (k == "t") return "最高级";
    if (k == "s") return "复数";
    if (k == "0") return "原型";
    return {};
}

std::string format_lemma_relation(std::string_view codes) {
    std::vector<std::string> names;
    for (char c : codes) {
        std::string s(1, c);
        auto name = format_exchange_key(s);
        if (!name.empty()) names.push_back(std::move(name));
    }
    std::string out;
    for (size_t i = 0; i < names.size(); ++i) {
        if (i > 0) out += "/";
        out += names[i];
    }
    return out;
}

struct ParsedExchange {
    std::string lemma;
    std::string lemma_rel;
    std::vector<std::pair<std::string, std::string>> forms;
};

ParsedExchange parse_exchange(const std::string& exchange) {
    ParsedExchange res;
    if (exchange.empty()) return res;

    // Preserve a readable order for forms.
    static const std::vector<std::string> order = {"s", "p", "d", "i", "3", "r", "t"};
    std::map<std::string, std::string> kv;
    for (const auto& part : split(exchange, '/')) {
        size_t colon = part.find(':');
        if (colon == std::string::npos || colon == 0) continue;
        std::string k = part.substr(0, colon);
        std::string v = part.substr(colon + 1);
        if (v.empty()) continue;
        if (k == "0") {
            res.lemma = v;
        } else if (k == "1") {
            res.lemma_rel = format_lemma_relation(v);
        } else {
            kv[k] = v;
        }
    }
    for (const auto& k : order) {
        auto it = kv.find(k);
        if (it != kv.end()) {
            res.forms.emplace_back(format_exchange_key(k), it->second);
        }
    }
    return res;
}

// Highlight leading part-of-speech prefix like "n. ", "vt. ", "[医] "
void print_meaning_line(const std::string& line, const Style& st, const char* indent) {
    std::string t = trim(line);
    if (t.empty()) return;

    // Check for "[domain] " prefix
    if (t.front() == '[') {
        size_t close = t.find(']');
        if (close != std::string::npos && close < 20) {
            std::cout << indent
                      << st.magenta() << t.substr(0, close + 1) << st.reset()
                      << t.substr(close + 1) << "\n";
            return;
        }
    }

    // Check for POS prefix like "n.", "vi.", "vt.", "a.", "adj.", "adv.", "prep.", "conj.", "interj.", "aux.", "pron.", "art.", "num."
    size_t dot = t.find('.');
    if (dot != std::string::npos && dot > 0 && dot <= 8) {
        bool all_alpha = true;
        for (size_t i = 0; i < dot; ++i) {
            if (!std::isalpha(static_cast<unsigned char>(t[i])) && t[i] != '/') {
                all_alpha = false;
                break;
            }
        }
        if (all_alpha) {
            std::cout << indent
                      << st.green() << st.bold() << t.substr(0, dot + 1) << st.reset()
                      << t.substr(dot + 1) << "\n";
            return;
        }
    }

    std::cout << indent << t << "\n";
}

void print_entry(const Entry& e, const DictionaryDB& db, KaikkiLoader& kaikki,
                 const Config& cfg, const Style& st,
                 bool is_lemma = false, const std::string& lemma_rel = {},
                 bool expand_kaikki_on_lemma = false) {
    const char* indent = is_lemma ? "    " : "  ";

    // Header line: word + phonetic
    if (is_lemma) {
        std::cout << "  " << st.dim() << "↳ 原型: " << st.reset()
                  << st.bold_cyan() << e.word << st.reset();
        if (!lemma_rel.empty()) {
            std::cout << st.dim() << " (" << lemma_rel << ")" << st.reset();
        }
    } else {
        std::cout << st.bold_cyan() << e.word << st.reset();
    }
    if (!e.phonetic.empty()) {
        std::cout << "  " << st.yellow() << "/" << e.phonetic << "/" << st.reset();
    }
    std::cout << "\n";

    // Metadata line: badges & frequency
    std::vector<std::string> meta;
    if (e.oxford > 0) {
        meta.push_back("牛津3000");
    }
    if (e.collins > 0) {
        std::string stars = "柯林斯 ";
        for (int i = 0; i < 5; ++i) stars += (i < e.collins ? "★" : "☆");
        meta.push_back(std::move(stars));
    }
    if (!e.tag.empty()) {
        std::string tags;
        for (const auto& t : split(e.tag, ' ')) {
            if (t.empty()) continue;
            if (!tags.empty()) tags += " ";
            tags += format_tag_name(t);
        }
        if (!tags.empty()) meta.push_back(std::move(tags));
    }
    if (!is_lemma && (e.bnc > 0 || e.frq > 0)) {
        std::string freq;
        if (e.bnc > 0) freq += "BNC #" + std::to_string(e.bnc);
        if (e.frq > 0) {
            if (!freq.empty()) freq += " · ";
            freq += "COCA #" + std::to_string(e.frq);
        }
        meta.push_back(std::move(freq));
    }
    if (!meta.empty()) {
        std::cout << indent << st.gray();
        for (size_t i = 0; i < meta.size(); ++i) {
            if (i > 0) std::cout << "  |  ";
            std::cout << "[" << meta[i] << "]";
        }
        std::cout << st.reset() << "\n";
    }

    // Chinese translation
    if (!e.translation.empty()) {
        for (const auto& line : split(e.translation, '\n')) {
            print_meaning_line(line, st, indent);
        }
    }

    // Word forms / exchanges
    auto ex = parse_exchange(e.exchange);
    if (!is_lemma && !ex.forms.empty()) {
        std::cout << indent << st.blue() << "词形: " << st.reset();
        for (size_t i = 0; i < ex.forms.size(); ++i) {
            if (i > 0) std::cout << st.gray() << "  ·  " << st.reset();
            std::cout << st.dim() << ex.forms[i].first << ": " << st.reset() << ex.forms[i].second;
        }
        std::cout << "\n";
    }

    // English definitions: Kaikki rich definitions + examples (with fallback to ECDICT brief definition)
    size_t parent_kaikki_senses = 0;
    const bool want_kaikki = cfg.show_en && (!is_lemma || expand_kaikki_on_lemma);
    bool printed_kaikki = false;

    if (want_kaikki) {
        if (const KaikkiDB* kdb = kaikki.get()) {
            auto k_entries = kdb->lookup(e.word, e.sw);
            for (const auto& ke : k_entries) parent_kaikki_senses += ke.senses.size();
            if (!k_entries.empty()) {
                KaikkiRenderOptions kopts;
                kopts.show_all = cfg.show_all;
                kopts.show_etym = cfg.show_etym;
                kopts.indent = indent;
                std::cout << "\n";
                print_kaikki_entries(k_entries, kopts, st);
                printed_kaikki = true;
            }
        } else {
            kaikki.warn_if_unavailable(st);
        }
    }

    if (!printed_kaikki && !e.definition.empty() && ((cfg.show_en && !is_lemma) || e.translation.empty())) {
        if (!e.translation.empty()) {
            std::cout << indent << st.dim() << "── English (ECDICT) ──" << st.reset() << "\n";
        }
        for (const auto& line : split(e.definition, '\n')) {
            std::string t = trim(line);
            if (!t.empty()) {
                std::cout << indent << st.dim() << t << st.reset() << "\n";
            }
        }
    }

    // Lemma info & automatic expansion for inflected forms
    if (!is_lemma && !cfg.no_lemma && !ex.lemma.empty() &&
        to_lower_ascii(ex.lemma) != to_lower_ascii(e.word)) {
        if (auto lemma_entry = db.lookup_exact(ex.lemma)) {
            bool expand_lemma_en = cfg.show_en && (parent_kaikki_senses <= 1);
            print_entry(*lemma_entry, db, kaikki, cfg, st, true, ex.lemma_rel, expand_lemma_en);
        }
    }
}

void print_list_rows(const std::vector<Entry>& rows, const Style& st) {
    size_t max_w = 0;
    for (const auto& r : rows) max_w = std::max(max_w, r.word.size());
    max_w = std::min<size_t>(max_w, 28);

    for (const auto& r : rows) {
        std::cout << "  " << st.bold_cyan() << r.word << st.reset();
        if (r.word.size() < max_w) {
            std::cout << std::string(max_w - r.word.size(), ' ');
        }
        std::cout << "  ";
        if (!r.phonetic.empty()) {
            std::cout << st.yellow() << "/" << r.phonetic << "/" << st.reset() << "  ";
        }
        std::string summary = !r.translation.empty()
                                  ? one_line_summary(r.translation, 90)
                                  : one_line_summary(r.definition, 90);
        std::cout << summary << "\n";
    }
}

bool lookup_and_print(const DictionaryDB& db, KaikkiLoader& kaikki,
                      const std::string& raw_query, const Config& cfg, const Style& st) {
    std::string q = trim(raw_query);
    if (q.empty()) return true;

    if (cfg.search_mode) {
        auto rows = db.prefix_search(q, cfg.limit);
        if (rows.empty()) {
            std::cout << st.red() << "未找到前缀匹配: " << st.reset() << q << "\n";
            return false;
        }
        print_list_rows(rows, st);
        return true;
    }

    // 1. Exact lookup on `word` (COLLATE NOCASE)
    if (auto exact = db.lookup_exact(q)) {
        print_entry(*exact, db, kaikki, cfg, st);
        return true;
    }

    // 2. Stripped lookup on `sw` (handles punctuation / hyphens / spaces)
    std::string sw = strip_word(q);
    if (!sw.empty()) {
        auto sw_rows = db.lookup_sw(sw);
        if (!sw_rows.empty()) {
            print_entry(sw_rows.front(), db, kaikki, cfg, st);
            return true;
        }
    }

    // 3. If -e is active, fallback to Kaikki-only entries (e.g. modern terms missing in ECDICT)
    if (cfg.show_en) {
        if (const KaikkiDB* kdb = kaikki.get()) {
            auto k_entries = kdb->lookup(q, sw);
            if (!k_entries.empty()) {
                std::cout << st.bold_cyan() << k_entries.front().word << st.reset();
                if (!k_entries.front().ipa.empty()) {
                    std::cout << "  " << st.yellow() << k_entries.front().ipa << st.reset();
                }
                std::cout << "\n";
                KaikkiRenderOptions kopts;
                kopts.show_all = cfg.show_all;
                kopts.show_etym = cfg.show_etym;
                kopts.indent = "  ";
                print_kaikki_entries(k_entries, kopts, st);
                return true;
            }
        }
    }

    // 4. Not found -> fuzzy typo suggestions
    std::cout << st.red() << "未找到词条: " << st.reset() << st.bold() << q << st.reset() << "\n";
    auto suggestions = db.suggest(q, std::min(cfg.limit, 8));
    if (!suggestions.empty()) {
        std::cout << st.dim() << "你是不是想查:" << st.reset() << "\n";
        print_list_rows(suggestions, st);
    }
    return false;
}

// ---------------- CLI & Main ----------------

std::string default_data_file(const char* env_var, const char* filename) {
    if (const char* env_db = std::getenv(env_var); env_db && *env_db) {
        return env_db;
    }
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        return (fs::path(xdg) / "ecdict" / filename).string();
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return (fs::path(home) / ".local" / "share" / "ecdict" / filename).string();
    }
    return filename;
}

void print_help(const char* prog) {
    std::cout << "ECDICT + Kaikki 终端英汉/英英词典 (离线 SQLite)\n\n"
              << "用法:\n"
              << "  " << prog << " [选项] <单词或短语...>\n"
              << "  " << prog << "                 # 进入交互式查词模式\n\n"
              << "选项:\n"
              << "  -b, --brief         简洁模式 (仅显示 ECDICT 中文释义与标签)\n"
              << "  -e, --en            详版模式 (默认开启，显示 Kaikki 长英文释义、例句与词源)\n"
              << "  -a, --all           展开全部英文释义与例句\n"
              << "  --no-etym           不显示词源\n"
              << "  -s, --search        前缀搜索模式 (例如: " << prog << " -s serend)\n"
              << "  -n <数量>           搜索/拼写建议的最大条数 (默认: 10)\n"
              << "  -i, --interactive   强制进入交互式查词模式\n"
              << "  --no-lemma          不自动展开变形词的原型释义\n"
              << "  --no-color          禁用彩色输出\n"
              << "  --db <路径>         指定 stardict.db 路径 (默认: ~/.local/share/ecdict/stardict.db)\n"
              << "  --kaikki-db <路径>  指定 kaikki-en.db 路径 (默认: ~/.local/share/ecdict/kaikki-en.db)\n"
              << "  -h, --help          显示帮助信息\n\n"
              << "环境变量:\n"
              << "  ECDICT_DB           自定义 stardict.db 路径\n"
              << "  KAIKKI_DB           自定义 kaikki-en.db 路径\n"
              << "  NO_COLOR            设为非空时禁用彩色输出\n";
}

int main(int argc, char* argv[]) {
    Config cfg;
    cfg.db_path = default_data_file("ECDICT_DB", "stardict.db");
    cfg.kaikki_db_path = default_data_file("KAIKKI_DB", "kaikki-en.db");

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_help(argv[0]);
            return 0;
        } else if (arg == "-b" || arg == "--brief") {
            cfg.show_en = false;
            cfg.show_all = false;
        } else if (arg == "-e" || arg == "--en") {
            cfg.show_en = true;
        } else if (arg == "-a" || arg == "--all") {
            cfg.show_all = true;
            cfg.show_en = true;
        } else if (arg == "--no-etym") {
            cfg.show_etym = false;
        } else if (arg == "-s" || arg == "--search") {
            cfg.search_mode = true;
        } else if (arg == "-i" || arg == "--interactive") {
            cfg.interactive = true;
        } else if (arg == "--no-lemma") {
            cfg.no_lemma = true;
        } else if (arg == "--no-color") {
            cfg.no_color = true;
        } else if (arg == "--db" && i + 1 < argc) {
            cfg.db_path = argv[++i];
        } else if (arg == "--kaikki-db" && i + 1 < argc) {
            cfg.kaikki_db_path = argv[++i];
        } else if ((arg == "-n" || arg == "--limit") && i + 1 < argc) {
            cfg.limit = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--") {
            for (int j = i + 1; j < argc; ++j) cfg.words.emplace_back(argv[j]);
            break;
        } else if (!arg.empty() && arg[0] == '-' && arg.size() > 1) {
            std::cerr << "未知选项: " << arg << " (使用 -h 查看帮助)\n";
            return 2;
        } else {
            cfg.words.push_back(std::move(arg));
        }
    }

    Style st;
    const char* env_no_color = std::getenv("NO_COLOR");
    st.enabled = !cfg.no_color && !(env_no_color && *env_no_color) && (isatty(STDOUT_FILENO) == 1);

    try {
        DictionaryDB db(cfg.db_path);
        KaikkiLoader kaikki(cfg.kaikki_db_path);

        // Piped stdin mode
        if (cfg.words.empty() && !cfg.interactive && !isatty(STDIN_FILENO)) {
            std::string line;
            bool first = true;
            while (std::getline(std::cin, line)) {
                line = trim(line);
                if (line.empty()) continue;
                if (!first) std::cout << "\n";
                first = false;
                lookup_and_print(db, kaikki, line, cfg, st);
            }
            return 0;
        }

        // Interactive REPL mode
        if (cfg.words.empty() || cfg.interactive) {
            std::setlocale(LC_ALL, "");
            rl_inhibit_completion = 1;
            using_history();
            stifle_history(500);
            std::string hist_path = default_data_file("ECDICT_HISTORY", "history");
            if (!hist_path.empty()) {
                read_history(hist_path.c_str());
            }

            auto make_prompt = [&]() {
                std::string label = cfg.search_mode ? "dict[前缀]> " : "dict> ";
                if (!st.enabled) return label;
                return std::string("\001") + st.green() + "\002" + label + "\001" + st.reset() + "\002";
            };
            auto print_repl_help = [&]() {
                std::cout << st.bold_cyan() << "交互模式命令:" << st.reset() << "\n"
                          << "  " << st.yellow() << "/s [前缀]" << st.reset() << "  单次前缀搜索；不带参数则切换前缀搜索模式\n"
                          << "  " << st.yellow() << "/n" << st.reset()         << "         返回普通查词模式\n"
                          << "  " << st.yellow() << "/b, /e" << st.reset()     << "     切换简洁 / 详版模式\n"
                          << "  " << st.yellow() << "/a" << st.reset()         << "         切换全部展开\n"
                          << "  " << st.yellow() << "/h" << st.reset()         << "         显示本帮助\n"
                          << "  " << st.yellow() << "q" << st.reset()          << "          退出交互模式\n";
            };
            const bool use_readline = (isatty(STDIN_FILENO) == 1);

            std::cout << st.bold_cyan() << "ECDICT + Kaikki 交互查词" << st.reset()
                      << st.dim() << " (回车查询，↑/↓ 历史；/s 前缀，/b 简洁，/a 全展开，/h 帮助，q 退出)" << st.reset() << "\n";
            std::string line;
            while (true) {
                if (use_readline) {
                    std::string prompt = make_prompt();
                    char* raw = readline(prompt.c_str());
                    if (!raw) {
                        std::cout << "\n";
                        break;
                    }
                    line = raw;
                    std::free(raw);
                } else {
                    std::string label = cfg.search_mode ? "dict[前缀]> " : "dict> ";
                    std::cout << st.green() << label << st.reset() << std::flush;
                    if (!std::getline(std::cin, line)) {
                        std::cout << "\n";
                        break;
                    }
                }
                line = trim(line);
                if (line.empty()) continue;
                if (line == "q" || line == ":q" || line == "/q" || line == "quit" || line == "exit") break;

                if (use_readline) {
                    HIST_ENTRY* last = history_get(history_length);
                    if (!last || line != last->line) {
                        add_history(line.c_str());
                    }
                }

                if (line == "/h" || line == "/help" || line == "/?") {
                    print_repl_help();
                    continue;
                }
                if (line == "/n") {
                    cfg.search_mode = false;
                    std::cout << st.dim() << "已切换到: 普通查词模式" << st.reset() << "\n";
                    continue;
                }
                if (line == "/b" || line == "/e") {
                    cfg.show_en = !cfg.show_en;
                    if (!cfg.show_en) cfg.show_all = false;
                    std::cout << st.dim() << "当前模式: " << (cfg.show_en ? "详版 (含 Kaikki 英英+例句)" : "简洁 (仅 ECDICT 中文)") << st.reset() << "\n";
                    continue;
                }
                if (line == "/a") {
                    cfg.show_all = !cfg.show_all;
                    if (cfg.show_all) cfg.show_en = true;
                    std::cout << st.dim() << "全部展开: " << (cfg.show_all ? "开" : "关") << st.reset() << "\n";
                    continue;
                }
                if (line == "/s") {
                    cfg.search_mode = !cfg.search_mode;
                    std::cout << st.dim() << "当前模式: "
                              << (cfg.search_mode ? "前缀搜索 (也可直接 /s <前缀>，再敲 /s 或 /n 返回)" : "普通查词")
                              << st.reset() << "\n";
                    continue;
                }
                if (line.rfind("/s ", 0) == 0) {
                    Config scfg = cfg;
                    scfg.search_mode = true;
                    lookup_and_print(db, kaikki, line.substr(3), scfg, st);
                    std::cout << "\n";
                    continue;
                }
                if (!line.empty() && line[0] == '/') {
                    std::cout << st.yellow() << "未知命令: " << line << " (输入 /h 查看帮助)" << st.reset() << "\n";
                    continue;
                }
                lookup_and_print(db, kaikki, line, cfg, st);
                std::cout << "\n";
            }
            if (use_readline && !hist_path.empty()) {
                std::error_code ec;
                fs::create_directories(fs::path(hist_path).parent_path(), ec);
                write_history(hist_path.c_str());
            }
            return 0;
        }

        // Direct CLI query mode
        if (cfg.search_mode || cfg.words.size() == 1) {
            std::string joined;
            for (size_t i = 0; i < cfg.words.size(); ++i) {
                if (i > 0) joined += ' ';
                joined += cfg.words[i];
            }
            return lookup_and_print(db, kaikki, joined, cfg, st) ? 0 : 1;
        }

        // Multiple arguments: first try as a phrase (e.g. `dic take off`),
        // otherwise look up each word individually (e.g. `dic apple banana`).
        std::string phrase;
        for (size_t i = 0; i < cfg.words.size(); ++i) {
            if (i > 0) phrase += ' ';
            phrase += cfg.words[i];
        }
        if (auto exact = db.lookup_exact(phrase)) {
            print_entry(*exact, db, kaikki, cfg, st);
            return 0;
        }
        std::string phrase_sw = strip_word(phrase);
        if (!phrase_sw.empty()) {
            auto sw_rows = db.lookup_sw(phrase_sw);
            if (!sw_rows.empty()) {
                print_entry(sw_rows.front(), db, kaikki, cfg, st);
                return 0;
            }
        }

        bool all_ok = true;
        for (size_t i = 0; i < cfg.words.size(); ++i) {
            if (i > 0) std::cout << "\n";
            if (!lookup_and_print(db, kaikki, cfg.words[i], cfg, st)) {
                all_ok = false;
            }
        }
        return all_ok ? 0 : 1;
    } catch (const std::exception& ex) {
        std::cerr << st.red() << "错误: " << st.reset() << ex.what() << "\n";
        return 1;
    }
}
