#pragma once

#include <sqlite3.h>

#include <string>
#include <vector>

#include "style.hpp"

struct KaikkiExample {
    std::string text;
    std::string ref;
};

struct KaikkiSense {
    std::string gloss;
    std::string tags;
    std::string synonyms;
    std::string antonyms;
    std::vector<KaikkiExample> examples;
};

struct KaikkiEntry {
    long long id = 0;
    std::string word;
    std::string pos;
    std::string ipa;
    std::string etymology;
    std::string synonyms;
    std::string antonyms;
    std::vector<KaikkiSense> senses;
};

struct KaikkiRenderOptions {
    bool show_all = false;
    bool show_etym = true;
    std::string indent = "  ";
};

class KaikkiDB {
public:
    explicit KaikkiDB(const std::string& path);
    ~KaikkiDB();

    KaikkiDB(const KaikkiDB&) = delete;
    KaikkiDB& operator=(const KaikkiDB&) = delete;

    std::vector<KaikkiEntry> lookup(const std::string& word, const std::string& sw) const;

private:
    static std::string col_text(sqlite3_stmt* stmt, int col);
    void prepare_statements();
    void populate_details(KaikkiEntry& entry) const;

    sqlite3* db_ = nullptr;
    sqlite3_stmt* stmt_word_ = nullptr;
    sqlite3_stmt* stmt_sw_ = nullptr;
    sqlite3_stmt* stmt_senses_ = nullptr;
    sqlite3_stmt* stmt_examples_ = nullptr;
};

void print_kaikki_entries(const std::vector<KaikkiEntry>& entries,
                          const KaikkiRenderOptions& opts,
                          const Style& st);
