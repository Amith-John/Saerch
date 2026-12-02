// Quick answers shown inline, Spotlight style: word definitions, Wikipedia summaries and currency
// conversion. The Fetch* functions block, so they run on worker threads.
//
// Services (all free, no key): dictionaryapi.dev (definitions), en.wikipedia.org (summaries),
// open.er-api.com (daily exchange rates). Only the word, topic or nothing at all (rates) is sent.
#pragma once
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <string>
#include <unordered_map>
#include <vector>

#include "net.h"

namespace Answers {

struct Card {
    std::wstring section;   // "Definition" / "Wikipedia"
    std::wstring title;     // the word or article title
    std::wstring subtitle;  // pronunciation and part of speech, or a short description
    std::wstring body;      // the definition or summary text
    std::wstring source;    // "Dictionary" / "Wikipedia"
    std::wstring url;       // opened by Enter
};

inline std::wstring UrlPart(const std::wstring& s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &u[0], n, nullptr, nullptr);
    std::wstring out;
    wchar_t buf[8];
    for (unsigned char c : u) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out.push_back((wchar_t)c);
        else swprintf(buf, 8, L"%%%02X", c), out += buf;
    }
    return out;
}

inline bool FetchDefinition(const std::wstring& word, Card& card) {
    std::string body;
    if (!Net::HttpGet(L"https://api.dictionaryapi.dev/api/v2/entries/en/" + UrlPart(word), body)) return false;
    Net::Json j;
    if (!Net::ParseJson(body, j) || j.type != Net::Json::Array || !j.size()) return false;
    const Net::Json& e = j.arr[0];
    card.section = L"Definition";
    card.source = L"Dictionary";
    card.title = e[L"word"].str.empty() ? word : e[L"word"].str;
    std::wstring phon = e[L"phonetic"].str;
    if (phon.empty())
        for (auto& p : e[L"phonetics"].arr)
            if (!p[L"text"].str.empty()) {
                phon = p[L"text"].str;
                break;
            }
    std::vector<std::wstring> parts;
    int n = 0;
    for (auto& m : e[L"meanings"].arr) {
        const std::wstring& pos = m[L"partOfSpeech"].str;
        if (!pos.empty() && std::find(parts.begin(), parts.end(), pos) == parts.end()) parts.push_back(pos);
        int perPos = 0;
        for (auto& d : m[L"definitions"].arr) {
            if (n >= 3 || perPos >= 2) break;
            if (d[L"definition"].str.empty()) continue;
            if (!card.body.empty()) card.body += L"\n";
            card.body += std::to_wstring(++n) + L".  " + (pos.empty() ? L"" : L"(" + pos + L")  ") + d[L"definition"].str;
            perPos++;
        }
    }
    if (card.body.empty()) return false;
    card.subtitle = phon;
    for (auto& p : parts) card.subtitle += (card.subtitle.empty() ? L"" : L"  ·  ") + p;
    card.url = L"https://en.wiktionary.org/wiki/" + UrlPart(card.title);
    return true;
}

inline bool FetchWikipedia(const std::wstring& query, Card& card) {
    std::string body;
    std::wstring url =
        L"https://en.wikipedia.org/w/api.php?action=query&format=json&prop=extracts%7Cinfo%7Cdescription&inprop=url"
        L"&exintro=1&explaintext=1&exsentences=3&redirects=1&generator=search&gsrlimit=1&gsrsearch=" +
        UrlPart(query);
    if (!Net::HttpGet(url, body)) return false;
    Net::Json j;
    if (!Net::ParseJson(body, j)) return false;
    const Net::Json& pages = j[L"query"][L"pages"];
    if (pages.type != Net::Json::Object || !pages.size()) return false;
    const Net::Json& p = pages.obj[0].second;
    std::wstring extract = p[L"extract"].str;
    if (extract.empty() || extract.find(L"may refer to") != std::wstring::npos) return false;
    // Drop empty parenthetical leftovers such as " ()" or "( ; )" from removed pronunciations.
    for (const wchar_t* junk : {L" ()", L" ( )", L"( ; ) "})
        for (size_t at; (at = extract.find(junk)) != std::wstring::npos;) extract.erase(at, wcslen(junk));
    card.section = L"Wikipedia";
    card.source = L"Wikipedia";
    card.title = p[L"title"].str;
    card.subtitle = p[L"description"].str;
    card.body = extract;
    card.url = p[L"fullurl"].str;
    return !card.title.empty();
}

// ---- Currency -----------------------------------------------------------------------------------

struct Rates {
    std::unordered_map<std::wstring, double> perUsd;  // "INR" -> 83.4
    std::wstring updated;                             // as given by the service
    long long fetchedAt = 0;                          // unix seconds
};

inline bool ParseRates(const std::string& json, Rates& r) {
    Net::Json j;
    if (!Net::ParseJson(json, j) || j[L"result"].str != L"success") return false;
    for (auto& kv : j[L"rates"].obj)
        if (kv.second.type == Net::Json::Number) r.perUsd[kv.first] = kv.second.num;
    r.updated = j[L"time_last_update_utc"].str;
    return !r.perUsd.empty();
}

inline bool FetchRates(std::string& json) { return Net::HttpGet(L"https://open.er-api.com/v6/latest/USD", json); }

// Words and symbols people type for currencies.
inline std::wstring CurrencyCode(const std::wstring& word) {
    static const std::pair<const wchar_t*, const wchar_t*> names[] = {
        {L"$", L"USD"}, {L"dollar", L"USD"}, {L"dollars", L"USD"}, {L"usd", L"USD"}, {L"bucks", L"USD"},
        {L"€", L"EUR"}, {L"euro", L"EUR"}, {L"euros", L"EUR"},
        {L"£", L"GBP"}, {L"pound", L"GBP"}, {L"pounds", L"GBP"}, {L"quid", L"GBP"},
        {L"₹", L"INR"}, {L"rupee", L"INR"}, {L"rupees", L"INR"}, {L"rs", L"INR"},
        {L"¥", L"JPY"}, {L"yen", L"JPY"}, {L"yuan", L"CNY"}, {L"rmb", L"CNY"}, {L"renminbi", L"CNY"},
        {L"dirham", L"AED"}, {L"dirhams", L"AED"}, {L"riyal", L"SAR"}, {L"riyals", L"SAR"},
        {L"won", L"KRW"}, {L"franc", L"CHF"}, {L"francs", L"CHF"}, {L"ruble", L"RUB"}, {L"rubles", L"RUB"},
        {L"peso", L"MXN"}, {L"pesos", L"MXN"}, {L"real", L"BRL"}, {L"reais", L"BRL"}, {L"baht", L"THB"},
        {L"ringgit", L"MYR"}, {L"dinar", L"KWD"}, {L"lira", L"TRY"}, {L"rand", L"ZAR"}, {L"taka", L"BDT"},
        {L"krona", L"SEK"}, {L"krone", L"NOK"}, {L"zloty", L"PLN"}, {L"bitcoin", L""},
    };
    std::wstring w = word;
    for (auto& c : w) c = towlower(c);
    for (auto& n : names)
        if (w == n.first) return n.second;
    if (w.size() == 3) {
        std::wstring up = w;
        for (auto& c : up) c = towupper(c);
        return up;  // checked against the rates table by the caller
    }
    return L"";
}

struct CurrencyQuery {
    double amount = 0;
    std::wstring from, to;  // ISO codes; `to` may be empty (then the local currency is used)
};

// "100 usd to inr", "$20 in euros", "50 gbp", "€15 = ₹", "1,250.50 aed to inr"
inline bool ParseCurrency(const std::wstring& text, const Rates& rates, CurrencyQuery& q) {
    std::wstring t;
    for (wchar_t c : text) t += towlower(c);
    // Split symbols and codes from numbers: "$20" -> "$ 20", "20$" -> "20 $", "1usd" -> "1 usd".
    std::wstring sp;
    for (size_t i = 0; i < t.size(); i++) {
        wchar_t c = t[i];
        bool sym = c == L'$' || c == L'€' || c == L'£' || c == L'₹' || c == L'¥';
        if (sym) {
            sp += L' ', sp += c, sp += L' ';
            continue;
        }
        if (i > 0 && iswdigit(t[i - 1]) && iswalpha(c)) sp += L' ';  // number, then a code
        sp += c;
    }
    std::vector<std::wstring> w;
    std::wstring cur;
    for (wchar_t c : sp) {
        if (c == L' ' || c == L'\t') {
            if (!cur.empty()) w.push_back(cur), cur.clear();
        } else cur += c;
    }
    if (!cur.empty()) w.push_back(cur);
    if (w.size() < 2 || w.size() > 5) return false;
    auto known = [&](const std::wstring& code) { return !code.empty() && rates.perUsd.count(code); };
    // Find the number.
    int ni = -1;
    for (int i = 0; i < (int)w.size(); i++) {
        std::wstring n;
        for (wchar_t c : w[i])
            if (c != L',') n += c;
        wchar_t* end = nullptr;
        double v = wcstod(n.c_str(), &end);
        if (!n.empty() && end && *end == 0) {
            q.amount = v;
            ni = i;
            break;
        }
    }
    if (ni < 0) return false;
    std::vector<std::wstring> rest;
    for (int i = 0; i < (int)w.size(); i++)
        if (i != ni && w[i] != L"to" && w[i] != L"in" && w[i] != L"=" && w[i] != L"into" && w[i] != L"->")
            rest.push_back(w[i]);
    if (rest.empty() || rest.size() > 2) return false;
    q.from = CurrencyCode(rest[0]);
    if (!known(q.from)) return false;
    q.to.clear();
    if (rest.size() == 2) {
        q.to = CurrencyCode(rest[1]);
        if (!known(q.to)) return false;
    }
    return true;
}

}  // namespace Answers
