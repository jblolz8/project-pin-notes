#include "core/SearchEngine.hpp"

#include "core/TextUtils.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pin_notes::core {

namespace {

std::vector<std::size_t> build_kmp_lps(std::string_view pattern) {
    const std::size_t m = pattern.size();
    if (m <= 1) {
        return {};
    }

    std::vector<std::size_t> lps(m, 0);
    std::size_t len = 0;
    std::size_t i = 1;
    while (i < m) {
        if (pattern[i] == pattern[len]) {
            ++len;
            lps[i] = len;
            ++i;
        } else if (len != 0) {
            len = lps[len - 1];
        } else {
            lps[i] = 0;
            ++i;
        }
    }
    return lps;
}

struct QueryToken {
    std::string lower;
    std::vector<std::size_t> lps;
};

bool contains_ascii_icase(std::string_view haystack, const QueryToken& token) noexcept {
    const std::string_view lower_needle = token.lower;
    const std::size_t n = haystack.size();
    const std::size_t m = lower_needle.size();
    if (m == 0) {
        return true;
    }
    if (m > n) {
        return false;
    }

    const char first = lower_needle[0];
    if (m == 1) {
        for (char c : haystack) {
            if (ascii_tolower(c) == first) {
                return true;
            }
        }
        return false;
    }

    std::size_t i = 0;
    std::size_t j = 0;
    while (i < n) {
        if (j == 0) {
            const std::size_t limit = n - m;
            while (i <= limit && ascii_tolower(haystack[i]) != first) {
                ++i;
            }
            if (i > limit) {
                return false;
            }
            ++i;
            j = 1;
        } else if (ascii_tolower(haystack[i]) == lower_needle[j]) {
            ++i;
            ++j;
            if (j == m) {
                return true;
            }
        } else {
            j = token.lps[j - 1];
        }
    }
    return false;
}

std::vector<QueryToken> tokenize_query(std::string_view query) {
    std::vector<std::string> folded_tokens;
    const std::size_t n = query.size();
    std::size_t pos = 0;
    while (pos < n) {
        const std::size_t ws = whitespace_prefix_len_utf8(query, pos);
        if (ws > 0) {
            pos += ws;
            continue;
        }
        const std::size_t start = pos;
        while (pos < n && whitespace_prefix_len_utf8(query, pos) == 0) {
            ++pos;
        }
        std::string folded;
        folded.reserve(pos - start);
        for (std::size_t k = start; k < pos; ++k) {
            folded.push_back(ascii_tolower(query[k]));
        }
        folded_tokens.push_back(std::move(folded));
    }

    if (folded_tokens.size() > 1) {
        std::sort(folded_tokens.begin(), folded_tokens.end(),
                  [](const std::string& a, const std::string& b) {
                      return a.size() != b.size() ? a.size() > b.size() : a < b;
                  });
        folded_tokens.erase(std::unique(folded_tokens.begin(), folded_tokens.end()),
                            folded_tokens.end());
    }

    std::vector<QueryToken> tokens;
    tokens.reserve(folded_tokens.size());
    for (std::string& tok : folded_tokens) {
        std::vector<std::size_t> lps = build_kmp_lps(tok);
        tokens.push_back(QueryToken{std::move(tok), std::move(lps)});
    }
    return tokens;
}

}  // namespace

std::vector<NoteId> search_notes(std::span<const NoteRecord> notes, std::string_view query) {
    if (notes.empty()) {
        return {};
    }

    const std::vector<QueryToken> tokens = tokenize_query(query);
    if (tokens.empty()) {
        std::vector<NoteId> all_ids;
        all_ids.reserve(notes.size());
        for (const NoteRecord& note : notes) {
            all_ids.push_back(note.id);
        }
        return all_ids;
    }

    struct RankedMatch {
        NoteId id;
        std::size_t title_hits;
    };

    std::vector<RankedMatch> matches;
    matches.reserve(notes.size());

    for (const NoteRecord& note : notes) {
        std::size_t title_hits = 0;
        bool matched_all = true;
        for (const QueryToken& tok : tokens) {
            if (contains_ascii_icase(note.title, tok) ||
                (note.kind == NoteKind::Opened &&
                 contains_ascii_icase(note.display_alias, tok))) {
                ++title_hits;
            } else if (!contains_ascii_icase(note.body, tok)) {
                matched_all = false;
                break;
            }
        }
        if (matched_all) {
            matches.push_back(RankedMatch{note.id, title_hits});
        }
    }

    std::stable_sort(matches.begin(), matches.end(),
                     [](const RankedMatch& a, const RankedMatch& b) {
                         return a.title_hits > b.title_hits;
                     });

    std::vector<NoteId> result;
    result.reserve(matches.size());
    for (const RankedMatch& entry : matches) {
        result.push_back(entry.id);
    }
    return result;
}

}  // namespace pin_notes::core
