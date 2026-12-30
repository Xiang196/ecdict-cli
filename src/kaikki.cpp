#include "kaikki.hpp"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace {

int pos_priority(const std::string& pos) {
    if (pos == "noun") return 1;
    if (pos == "verb") return 2;
    if (pos == "adj") return 3;
    if (pos == "adv") return 4;
    if (pos == "prep") return 5;
    if (pos == "conj") return 6;
    if (pos == "pron") return 7;
    if (pos == "det") return 8;
    if (pos == "intj" || pos == "interj") return 9;
    if (pos == "phrase") return 10;
    if (pos == "name") return 50;
    return 20;
}

std::string normalize_pos_label(const std::string& pos) {
    if (pos == "adj") return "adjective";
    if (pos == "adv") return "adverb";
    if (pos == "prep") return "preposition";
    if (pos == "conj") return "conjunction";
    if (pos == "pron") return "pronoun";
    if (pos == "det") return "determiner";
    if (pos == "intj") return "interjection";
    if (pos == "name") return "proper noun";
    return pos;
}

std::string to_lower_ascii_local(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

// Strip Wiktionary's noisy flat "Etymology tree ... English <word> " prefix if present.
std::string clean_etymology(const std::string& etym, const std::string& word) {
    constexpr std::string_view kTreePrefix = "Etymology tree ";
    if (etym.rfind(kTreePrefix, 0) != 0) return etym;

    std::string low_etym = to_lower_ascii_local(etym);
    std::string marker = "english " + to_lower_ascii_local(word) + " ";
    size_t pos = low_etym.find(marker);
    if (pos != std::string::npos) {
        size_t start = pos + marker.size();
        while (start < etym.size() && etym[start] == ' ') ++start;
        if (start < etym.size()) return etym.substr(start);
    }
    // Fallback: look for common prose starters like "From ", "Borrowed ", "Coined ", "Compare "
    for (const char* starter : {"From ", "Borrowed ", "Coined ", "Derived ", "Compound ", "Blend ", "Back-formation "}) {
        size_t p = etym.find(starter, kTreePrefix.size());
        if (p != std::string::npos) return etym.substr(p);
    }
    return etym;
}

}  // namespace

KaikkiDB::KaikkiDB(const std::string& path) {
    int rc = sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr);
    if (rc != SQLITE_OK) {
        std::string err = db_ ? sqlite3_errmsg(db_) : "out of memory";
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        throw std::runtime_error("无法打开 Kaikki 词库 " + path + ": " + err);
    }
    prepare_statements();
}

KaikkiDB::~KaikkiDB() {
    sqlite3_finalize(stmt_word_);
    sqlite3_finalize(stmt_sw_);
    sqlite3_finalize(stmt_senses_);
    sqlite3_finalize(stmt_examples_);
    if (db_) sqlite3_close(db_);
}

std::string KaikkiDB::col_text(sqlite3_stmt* stmt, int col) {
    const unsigned char* txt = sqlite3_column_text(stmt, col);
    if (!txt) return {};
    return reinterpret_cast<const char*>(txt);
}

void KaikkiDB::prepare_statements() {
    const char* sql_word =
        "SELECT id, word, pos, ipa, etymology, synonyms, antonyms "
        "FROM entries WHERE word = ?1 LIMIT 32;";
    const char* sql_sw =
        "SELECT id, word, pos, ipa, etymology, synonyms, antonyms "
        "FROM entries WHERE sw = ?1 LIMIT 32;";
    const char* sql_senses =
        "SELECT id, gloss, tags, synonyms, antonyms "
        "FROM senses WHERE entry_id = ?1 ORDER BY sense_idx ASC;";
    const char* sql_examples =
        "SELECT text, ref "
        "FROM examples WHERE sense_id = ?1 ORDER BY ex_idx ASC;";

    if (sqlite3_prepare_v2(db_, sql_word, -1, &stmt_word_, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, sql_sw, -1, &stmt_sw_, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, sql_senses, -1, &stmt_senses_, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_, sql_examples, -1, &stmt_examples_, nullptr) != SQLITE_OK) {
        throw std::runtime_error(std::string("Kaikki SQL 预处理失败: ") + sqlite3_errmsg(db_));
    }
}

void KaikkiDB::populate_details(KaikkiEntry& entry) const {
    sqlite3_reset(stmt_senses_);
    sqlite3_clear_bindings(stmt_senses_);
    sqlite3_bind_int64(stmt_senses_, 1, entry.id);

    std::vector<long long> sense_ids;
    while (sqlite3_step(stmt_senses_) == SQLITE_ROW) {
        long long sid = sqlite3_column_int64(stmt_senses_, 0);
        KaikkiSense s;
        s.gloss    = col_text(stmt_senses_, 1);
        s.tags     = col_text(stmt_senses_, 2);
        s.synonyms = col_text(stmt_senses_, 3);
        s.antonyms = col_text(stmt_senses_, 4);
        entry.senses.push_back(std::move(s));
        sense_ids.push_back(sid);
    }

    for (size_t i = 0; i < sense_ids.size(); ++i) {
        sqlite3_reset(stmt_examples_);
        sqlite3_clear_bindings(stmt_examples_);
        sqlite3_bind_int64(stmt_examples_, 1, sense_ids[i]);
        while (sqlite3_step(stmt_examples_) == SQLITE_ROW) {
            KaikkiExample ex;
            ex.text = col_text(stmt_examples_, 0);
            ex.ref  = col_text(stmt_examples_, 1);
            entry.senses[i].examples.push_back(std::move(ex));
        }
    }
}

std::vector<KaikkiEntry> KaikkiDB::lookup(const std::string& word, const std::string& sw) const {
    auto fetch = [&](sqlite3_stmt* stmt, const std::string& key) {
        std::vector<KaikkiEntry> out;
        if (key.empty()) return out;
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_text(stmt, 1, key.c_str(), static_cast<int>(key.size()), SQLITE_TRANSIENT);
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            KaikkiEntry e;
            e.id        = sqlite3_column_int64(stmt, 0);
            e.word      = col_text(stmt, 1);
            e.pos       = col_text(stmt, 2);
            e.ipa       = col_text(stmt, 3);
            e.etymology = col_text(stmt, 4);
            e.synonyms  = col_text(stmt, 5);
            e.antonyms  = col_text(stmt, 6);
            out.push_back(std::move(e));
        }
        return out;
    };

    auto entries = fetch(stmt_word_, word);
    if (entries.empty() && !sw.empty()) {
        entries = fetch(stmt_sw_, sw);
    }
    if (entries.empty()) return entries;

    // Prioritize exact case match first, then standard POS order, then original ID order.
    std::stable_sort(entries.begin(), entries.end(), [&](const KaikkiEntry& a, const KaikkiEntry& b) {
        bool a_exact = (a.word == word);
        bool b_exact = (b.word == word);
        if (a_exact != b_exact) return a_exact > b_exact;
        int pa = pos_priority(a.pos);
        int pb = pos_priority(b.pos);
        if (pa != pb) return pa < pb;
        return a.id < b.id;
    });

    for (auto& e : entries) {
        populate_details(e);
    }
    return entries;
}

void print_kaikki_entries(const std::vector<KaikkiEntry>& entries,
                          const KaikkiRenderOptions& opts,
                          const Style& st) {
    if (entries.empty()) return;

    // Filter out different-case proper nouns when exact-case entries exist (unless --all).
    std::vector<const KaikkiEntry*> filtered;
    const std::string& primary_word = entries.front().word;
    bool has_common_entry = false;
    for (const auto& e : entries) {
        if (e.word == primary_word && e.pos != "name") {
            has_common_entry = true;
            break;
        }
    }
    for (const auto& e : entries) {
        if (!opts.show_all && has_common_entry && e.pos == "name" && e.word != primary_word) {
            continue;
        }
        filtered.push_back(&e);
    }
    if (filtered.empty()) {
        for (const auto& e : entries) filtered.push_back(&e);
    }

    const size_t max_entries = opts.show_all ? filtered.size() : std::min<size_t>(filtered.size(), 4);
    const size_t max_senses_per_entry = opts.show_all ? 1000 : 5;
    const size_t max_examples_per_sense = opts.show_all ? 100 : 2;

    std::cout << opts.indent << st.dim() << "── English (Wiktionary / Kaikki) ──" << st.reset() << "\n";

    std::unordered_set<std::string> printed_etyms;
    size_t hidden_senses_total = 0;

    for (size_t ei = 0; ei < max_entries; ++ei) {
        const auto& e = *filtered[ei];
        if (e.senses.empty()) continue;

        if (ei > 0) std::cout << "\n";

        std::cout << opts.indent << st.green() << st.bold()
                  << "[" << normalize_pos_label(e.pos) << "]" << st.reset();
        if (e.word != primary_word) {
            std::cout << " " << st.cyan() << e.word << st.reset();
        }
        std::cout << "\n";

        size_t shown_senses = std::min(e.senses.size(), max_senses_per_entry);
        if (e.senses.size() > shown_senses) {
            hidden_senses_total += (e.senses.size() - shown_senses);
        }

        std::string last_parent;
        const std::string sep = " — ";

        for (size_t si = 0; si < shown_senses; ++si) {
            const auto& s = e.senses[si];
            std::string gloss_display = s.gloss;
            size_t sep_pos = s.gloss.find(sep);
            if (sep_pos != std::string::npos) {
                std::string parent = s.gloss.substr(0, sep_pos);
                std::string child = s.gloss.substr(sep_pos + sep.size());
                if (parent == last_parent && !child.empty()) {
                    gloss_display = "↳ " + child;
                } else {
                    last_parent = std::move(parent);
                }
            } else {
                last_parent.clear();
            }

            std::cout << opts.indent << "  " << st.yellow() << (si + 1) << ". " << st.reset();
            if (!s.tags.empty()) {
                std::cout << st.magenta() << "(" << s.tags << ") " << st.reset();
            }
            std::cout << gloss_display << "\n";

            size_t shown_ex = std::min(s.examples.size(), max_examples_per_sense);
            for (size_t xi = 0; xi < shown_ex; ++xi) {
                const auto& ex = s.examples[xi];
                std::cout << opts.indent << "     " << st.gray() << "• " << st.reset()
                          << st.dim() << st.italic() << ex.text << st.reset() << "\n";
            }

            if (!s.synonyms.empty()) {
                std::cout << opts.indent << "     " << st.blue() << "同义: " << st.reset()
                          << st.dim() << s.synonyms << st.reset() << "\n";
            }
            if (!s.antonyms.empty()) {
                std::cout << opts.indent << "     " << st.blue() << "反义: " << st.reset()
                          << st.dim() << s.antonyms << st.reset() << "\n";
            }
        }

        if (!e.synonyms.empty()) {
            std::cout << opts.indent << "  " << st.blue() << "同义: " << st.reset()
                      << st.dim() << e.synonyms << st.reset() << "\n";
        }
        if (!e.antonyms.empty()) {
            std::cout << opts.indent << "  " << st.blue() << "反义: " << st.reset()
                      << st.dim() << e.antonyms << st.reset() << "\n";
        }
        if (opts.show_etym && !e.etymology.empty()) {
            std::string etym_clean = clean_etymology(e.etymology, e.word);
            if (!etym_clean.empty() && printed_etyms.insert(etym_clean).second) {
                std::cout << opts.indent << "  " << st.blue() << "词源: " << st.reset()
                          << st.dim() << etym_clean << st.reset() << "\n";
            }
        }
    }

    size_t hidden_entries = entries.size() - max_entries;
    if (!opts.show_all && (hidden_senses_total > 0 || hidden_entries > 0)) {
        std::cout << opts.indent << st.gray() << "... 还有 ";
        if (hidden_senses_total > 0) {
            std::cout << hidden_senses_total << " 条释义";
        }
        if (hidden_senses_total > 0 && hidden_entries > 0) {
            std::cout << " 和 ";
        }
        if (hidden_entries > 0) {
            std::cout << hidden_entries << " 个其他词性条目";
        }
        std::cout << " (使用 -a 展开全部)" << st.reset() << "\n";
    }
}
