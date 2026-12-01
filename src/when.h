// World clock and date maths, answered offline from Windows' own time zone database.
//   time in tokyo · tokyo time · 10am pst to ist · 15:30 london in new york · 9pm sydney
//   today + 30 days · in 3 weeks · 10 days ago · days until 25 dec · days since 1 jan 2026
//   what day is 25 december 2027 · christmas · tomorrow · now
#pragma once
#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <string>
#include <unordered_map>
#include <vector>

namespace When {

struct Answer {
    std::wstring section;   // "World Clock" / "Date"
    std::wstring title;     // the answer, drawn large
    std::wstring subtitle;  // context
    std::wstring copy;      // what Enter copies
};

struct ZoneName {
    const wchar_t* name;
    const wchar_t* key;    // Windows time zone id
    const wchar_t* label;  // shown to the user
};

// Cities, countries and abbreviations people type, mapped to Windows time zones.
static const ZoneName kZones[] = {
    {L"utc", L"UTC", L"UTC"}, {L"gmt", L"UTC", L"GMT"}, {L"zulu", L"UTC", L"UTC"},
    {L"london", L"GMT Standard Time", L"London"}, {L"uk", L"GMT Standard Time", L"UK"},
    {L"england", L"GMT Standard Time", L"England"}, {L"bst", L"GMT Standard Time", L"UK"},
    {L"dublin", L"GMT Standard Time", L"Dublin"}, {L"ireland", L"GMT Standard Time", L"Ireland"},
    {L"lisbon", L"GMT Standard Time", L"Lisbon"}, {L"portugal", L"GMT Standard Time", L"Portugal"},
    {L"reykjavik", L"Greenwich Standard Time", L"Reykjavík"}, {L"accra", L"Greenwich Standard Time", L"Accra"},
    {L"berlin", L"W. Europe Standard Time", L"Berlin"}, {L"germany", L"W. Europe Standard Time", L"Germany"},
    {L"amsterdam", L"W. Europe Standard Time", L"Amsterdam"}, {L"netherlands", L"W. Europe Standard Time", L"Netherlands"},
    {L"rome", L"W. Europe Standard Time", L"Rome"}, {L"italy", L"W. Europe Standard Time", L"Italy"},
    {L"milan", L"W. Europe Standard Time", L"Milan"}, {L"vienna", L"W. Europe Standard Time", L"Vienna"},
    {L"zurich", L"W. Europe Standard Time", L"Zürich"}, {L"switzerland", L"W. Europe Standard Time", L"Switzerland"},
    {L"stockholm", L"W. Europe Standard Time", L"Stockholm"}, {L"sweden", L"W. Europe Standard Time", L"Sweden"},
    {L"oslo", L"W. Europe Standard Time", L"Oslo"}, {L"norway", L"W. Europe Standard Time", L"Norway"},
    {L"cet", L"W. Europe Standard Time", L"Central Europe"}, {L"cest", L"W. Europe Standard Time", L"Central Europe"},
    {L"paris", L"Romance Standard Time", L"Paris"}, {L"france", L"Romance Standard Time", L"France"},
    {L"madrid", L"Romance Standard Time", L"Madrid"}, {L"spain", L"Romance Standard Time", L"Spain"},
    {L"barcelona", L"Romance Standard Time", L"Barcelona"}, {L"brussels", L"Romance Standard Time", L"Brussels"},
    {L"copenhagen", L"Romance Standard Time", L"Copenhagen"}, {L"denmark", L"Romance Standard Time", L"Denmark"},
    {L"warsaw", L"Central European Standard Time", L"Warsaw"}, {L"poland", L"Central European Standard Time", L"Poland"},
    {L"prague", L"Central Europe Standard Time", L"Prague"}, {L"budapest", L"Central Europe Standard Time", L"Budapest"},
    {L"belgrade", L"Central Europe Standard Time", L"Belgrade"},
    {L"athens", L"GTB Standard Time", L"Athens"}, {L"greece", L"GTB Standard Time", L"Greece"},
    {L"bucharest", L"GTB Standard Time", L"Bucharest"},
    {L"helsinki", L"FLE Standard Time", L"Helsinki"}, {L"finland", L"FLE Standard Time", L"Finland"},
    {L"kyiv", L"FLE Standard Time", L"Kyiv"}, {L"kiev", L"FLE Standard Time", L"Kyiv"},
    {L"ukraine", L"FLE Standard Time", L"Ukraine"}, {L"riga", L"FLE Standard Time", L"Riga"},
    {L"sofia", L"FLE Standard Time", L"Sofia"}, {L"vilnius", L"FLE Standard Time", L"Vilnius"},
    {L"tallinn", L"FLE Standard Time", L"Tallinn"}, {L"eet", L"FLE Standard Time", L"Eastern Europe"},
    {L"istanbul", L"Turkey Standard Time", L"Istanbul"}, {L"turkey", L"Turkey Standard Time", L"Turkey"},
    {L"jerusalem", L"Israel Standard Time", L"Jerusalem"}, {L"tel aviv", L"Israel Standard Time", L"Tel Aviv"},
    {L"israel", L"Israel Standard Time", L"Israel"}, {L"cairo", L"Egypt Standard Time", L"Cairo"},
    {L"egypt", L"Egypt Standard Time", L"Egypt"},
    {L"johannesburg", L"South Africa Standard Time", L"Johannesburg"}, {L"cape town", L"South Africa Standard Time", L"Cape Town"},
    {L"south africa", L"South Africa Standard Time", L"South Africa"},
    {L"lagos", L"W. Central Africa Standard Time", L"Lagos"}, {L"nigeria", L"W. Central Africa Standard Time", L"Nigeria"},
    {L"nairobi", L"E. Africa Standard Time", L"Nairobi"}, {L"kenya", L"E. Africa Standard Time", L"Kenya"},
    {L"moscow", L"Russian Standard Time", L"Moscow"}, {L"russia", L"Russian Standard Time", L"Moscow"},
    {L"msk", L"Russian Standard Time", L"Moscow"},
    {L"riyadh", L"Arab Standard Time", L"Riyadh"}, {L"saudi", L"Arab Standard Time", L"Saudi Arabia"},
    {L"saudi arabia", L"Arab Standard Time", L"Saudi Arabia"}, {L"kuwait", L"Arab Standard Time", L"Kuwait"},
    {L"doha", L"Arab Standard Time", L"Doha"}, {L"qatar", L"Arab Standard Time", L"Qatar"},
    {L"bahrain", L"Arab Standard Time", L"Bahrain"},
    {L"dubai", L"Arabian Standard Time", L"Dubai"}, {L"abu dhabi", L"Arabian Standard Time", L"Abu Dhabi"},
    {L"uae", L"Arabian Standard Time", L"UAE"}, {L"muscat", L"Arabian Standard Time", L"Muscat"},
    {L"oman", L"Arabian Standard Time", L"Oman"}, {L"gst", L"Arabian Standard Time", L"Gulf"},
    {L"tehran", L"Iran Standard Time", L"Tehran"}, {L"iran", L"Iran Standard Time", L"Iran"},
    {L"kabul", L"Afghanistan Standard Time", L"Kabul"},
    {L"karachi", L"Pakistan Standard Time", L"Karachi"}, {L"lahore", L"Pakistan Standard Time", L"Lahore"},
    {L"islamabad", L"Pakistan Standard Time", L"Islamabad"}, {L"pakistan", L"Pakistan Standard Time", L"Pakistan"},
    {L"pkt", L"Pakistan Standard Time", L"Pakistan"},
    {L"india", L"India Standard Time", L"India"}, {L"ist", L"India Standard Time", L"India"},
    {L"delhi", L"India Standard Time", L"Delhi"}, {L"new delhi", L"India Standard Time", L"New Delhi"},
    {L"mumbai", L"India Standard Time", L"Mumbai"}, {L"bombay", L"India Standard Time", L"Mumbai"},
    {L"bangalore", L"India Standard Time", L"Bengaluru"}, {L"bengaluru", L"India Standard Time", L"Bengaluru"},
    {L"chennai", L"India Standard Time", L"Chennai"}, {L"kolkata", L"India Standard Time", L"Kolkata"},
    {L"hyderabad", L"India Standard Time", L"Hyderabad"}, {L"pune", L"India Standard Time", L"Pune"},
    {L"kochi", L"India Standard Time", L"Kochi"}, {L"cochin", L"India Standard Time", L"Kochi"},
    {L"kerala", L"India Standard Time", L"Kerala"}, {L"trivandrum", L"India Standard Time", L"Thiruvananthapuram"},
    {L"thiruvananthapuram", L"India Standard Time", L"Thiruvananthapuram"}, {L"goa", L"India Standard Time", L"Goa"},
    {L"colombo", L"Sri Lanka Standard Time", L"Colombo"}, {L"sri lanka", L"Sri Lanka Standard Time", L"Sri Lanka"},
    {L"kathmandu", L"Nepal Standard Time", L"Kathmandu"}, {L"nepal", L"Nepal Standard Time", L"Nepal"},
    {L"dhaka", L"Bangladesh Standard Time", L"Dhaka"}, {L"bangladesh", L"Bangladesh Standard Time", L"Bangladesh"},
    {L"yangon", L"Myanmar Standard Time", L"Yangon"},
    {L"bangkok", L"SE Asia Standard Time", L"Bangkok"}, {L"thailand", L"SE Asia Standard Time", L"Thailand"},
    {L"hanoi", L"SE Asia Standard Time", L"Hanoi"}, {L"vietnam", L"SE Asia Standard Time", L"Vietnam"},
    {L"ho chi minh", L"SE Asia Standard Time", L"Ho Chi Minh City"}, {L"jakarta", L"SE Asia Standard Time", L"Jakarta"},
    {L"indonesia", L"SE Asia Standard Time", L"Jakarta"},
    {L"singapore", L"Singapore Standard Time", L"Singapore"}, {L"sgt", L"Singapore Standard Time", L"Singapore"},
    {L"kuala lumpur", L"Singapore Standard Time", L"Kuala Lumpur"}, {L"malaysia", L"Singapore Standard Time", L"Malaysia"},
    {L"manila", L"Singapore Standard Time", L"Manila"}, {L"philippines", L"Singapore Standard Time", L"Philippines"},
    {L"beijing", L"China Standard Time", L"Beijing"}, {L"shanghai", L"China Standard Time", L"Shanghai"},
    {L"shenzhen", L"China Standard Time", L"Shenzhen"}, {L"china", L"China Standard Time", L"China"},
    {L"hong kong", L"China Standard Time", L"Hong Kong"}, {L"hkt", L"China Standard Time", L"Hong Kong"},
    {L"taipei", L"Taipei Standard Time", L"Taipei"}, {L"taiwan", L"Taipei Standard Time", L"Taiwan"},
    {L"tokyo", L"Tokyo Standard Time", L"Tokyo"}, {L"osaka", L"Tokyo Standard Time", L"Osaka"},
    {L"kyoto", L"Tokyo Standard Time", L"Kyoto"}, {L"japan", L"Tokyo Standard Time", L"Japan"},
    {L"jst", L"Tokyo Standard Time", L"Japan"},
    {L"seoul", L"Korea Standard Time", L"Seoul"}, {L"korea", L"Korea Standard Time", L"Korea"},
    {L"south korea", L"Korea Standard Time", L"South Korea"}, {L"kst", L"Korea Standard Time", L"Korea"},
    {L"perth", L"W. Australia Standard Time", L"Perth"}, {L"adelaide", L"Cen. Australia Standard Time", L"Adelaide"},
    {L"darwin", L"AUS Central Standard Time", L"Darwin"}, {L"brisbane", L"E. Australia Standard Time", L"Brisbane"},
    {L"sydney", L"AUS Eastern Standard Time", L"Sydney"}, {L"melbourne", L"AUS Eastern Standard Time", L"Melbourne"},
    {L"canberra", L"AUS Eastern Standard Time", L"Canberra"}, {L"australia", L"AUS Eastern Standard Time", L"Sydney"},
    {L"aest", L"AUS Eastern Standard Time", L"Eastern Australia"}, {L"aedt", L"AUS Eastern Standard Time", L"Eastern Australia"},
    {L"hobart", L"Tasmania Standard Time", L"Hobart"},
    {L"auckland", L"New Zealand Standard Time", L"Auckland"}, {L"wellington", L"New Zealand Standard Time", L"Wellington"},
    {L"new zealand", L"New Zealand Standard Time", L"New Zealand"}, {L"nzst", L"New Zealand Standard Time", L"New Zealand"},
    {L"honolulu", L"Hawaiian Standard Time", L"Honolulu"}, {L"hawaii", L"Hawaiian Standard Time", L"Hawaii"},
    {L"hst", L"Hawaiian Standard Time", L"Hawaii"}, {L"anchorage", L"Alaskan Standard Time", L"Anchorage"},
    {L"alaska", L"Alaskan Standard Time", L"Alaska"},
    {L"los angeles", L"Pacific Standard Time", L"Los Angeles"}, {L"la", L"Pacific Standard Time", L"Los Angeles"},
    {L"san francisco", L"Pacific Standard Time", L"San Francisco"}, {L"sf", L"Pacific Standard Time", L"San Francisco"},
    {L"seattle", L"Pacific Standard Time", L"Seattle"}, {L"vancouver", L"Pacific Standard Time", L"Vancouver"},
    {L"las vegas", L"Pacific Standard Time", L"Las Vegas"}, {L"california", L"Pacific Standard Time", L"California"},
    {L"pst", L"Pacific Standard Time", L"Pacific Time"}, {L"pdt", L"Pacific Standard Time", L"Pacific Time"},
    {L"pt", L"Pacific Standard Time", L"Pacific Time"}, {L"pacific", L"Pacific Standard Time", L"Pacific Time"},
    {L"phoenix", L"US Mountain Standard Time", L"Phoenix"}, {L"arizona", L"US Mountain Standard Time", L"Arizona"},
    {L"denver", L"Mountain Standard Time", L"Denver"}, {L"mst", L"Mountain Standard Time", L"Mountain Time"},
    {L"mdt", L"Mountain Standard Time", L"Mountain Time"}, {L"mountain", L"Mountain Standard Time", L"Mountain Time"},
    {L"chicago", L"Central Standard Time", L"Chicago"}, {L"houston", L"Central Standard Time", L"Houston"},
    {L"dallas", L"Central Standard Time", L"Dallas"}, {L"austin", L"Central Standard Time", L"Austin"},
    {L"texas", L"Central Standard Time", L"Texas"}, {L"cst", L"Central Standard Time", L"Central Time"},
    {L"cdt", L"Central Standard Time", L"Central Time"}, {L"central", L"Central Standard Time", L"Central Time"},
    {L"mexico city", L"Central Standard Time (Mexico)", L"Mexico City"}, {L"mexico", L"Central Standard Time (Mexico)", L"Mexico City"},
    {L"new york", L"Eastern Standard Time", L"New York"}, {L"nyc", L"Eastern Standard Time", L"New York"},
    {L"ny", L"Eastern Standard Time", L"New York"}, {L"boston", L"Eastern Standard Time", L"Boston"},
    {L"washington", L"Eastern Standard Time", L"Washington, D.C."}, {L"miami", L"Eastern Standard Time", L"Miami"},
    {L"atlanta", L"Eastern Standard Time", L"Atlanta"}, {L"toronto", L"Eastern Standard Time", L"Toronto"},
    {L"montreal", L"Eastern Standard Time", L"Montréal"}, {L"ottawa", L"Eastern Standard Time", L"Ottawa"},
    {L"canada", L"Eastern Standard Time", L"Toronto"}, {L"usa", L"Eastern Standard Time", L"New York"},
    {L"us", L"Eastern Standard Time", L"New York"}, {L"america", L"Eastern Standard Time", L"New York"},
    {L"est", L"Eastern Standard Time", L"Eastern Time"}, {L"edt", L"Eastern Standard Time", L"Eastern Time"},
    {L"et", L"Eastern Standard Time", L"Eastern Time"}, {L"eastern", L"Eastern Standard Time", L"Eastern Time"},
    {L"halifax", L"Atlantic Standard Time", L"Halifax"}, {L"st johns", L"Newfoundland Standard Time", L"St. John's"},
    {L"sao paulo", L"E. South America Standard Time", L"São Paulo"}, {L"são paulo", L"E. South America Standard Time", L"São Paulo"},
    {L"rio", L"E. South America Standard Time", L"Rio de Janeiro"}, {L"brazil", L"E. South America Standard Time", L"São Paulo"},
    {L"buenos aires", L"Argentina Standard Time", L"Buenos Aires"}, {L"argentina", L"Argentina Standard Time", L"Argentina"},
    {L"bogota", L"SA Pacific Standard Time", L"Bogotá"}, {L"lima", L"SA Pacific Standard Time", L"Lima"},
    {L"santiago", L"Pacific SA Standard Time", L"Santiago"}, {L"chile", L"Pacific SA Standard Time", L"Chile"},
};

inline std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = towlower(c);
    return s;
}

inline std::wstring TrimW(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t,?.!");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t,?.!");
    return s.substr(a, b - a + 1);
}

inline bool StartsWith(const std::wstring& s, const wchar_t* p, std::wstring* rest = nullptr) {
    size_t n = wcslen(p);
    if (s.compare(0, n, p) != 0) return false;
    if (rest) *rest = TrimW(s.substr(n));
    return true;
}

// "here" / "local" means this PC's zone (key left empty).
inline const ZoneName* FindZone(const std::wstring& raw, bool* isLocal = nullptr) {
    std::wstring s = TrimW(Lower(raw));
    if (isLocal) *isLocal = false;
    if (s == L"here" || s == L"local" || s == L"my time" || s == L"local time") {
        if (isLocal) *isLocal = true;
        return nullptr;
    }
    for (auto& z : kZones)
        if (s == z.name) return &z;
    return nullptr;
}

inline bool GetZone(const wchar_t* key, DYNAMIC_TIME_ZONE_INFORMATION& out) {
    static std::unordered_map<std::wstring, DYNAMIC_TIME_ZONE_INFORMATION> cache;
    auto it = cache.find(key);
    if (it != cache.end()) {
        out = it->second;
        return true;
    }
    typedef DWORD(WINAPI * Enum_t)(DWORD, PDYNAMIC_TIME_ZONE_INFORMATION);
    static auto fn = (Enum_t)GetProcAddress(GetModuleHandleW(L"advapi32.dll"), "EnumDynamicTimeZoneInformation");
    if (!fn) return false;
    DYNAMIC_TIME_ZONE_INFORMATION d;
    for (DWORD i = 0; fn(i, &d) == ERROR_SUCCESS; i++)
        if (_wcsicmp(d.TimeZoneKeyName, key) == 0) {
            cache[key] = d;
            out = d;
            return true;
        }
    return false;
}

inline ULONGLONG ToTicks(const SYSTEMTIME& st) {
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    return ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}
inline SYSTEMTIME FromTicks(ULONGLONG t) {
    FILETIME ft = {(DWORD)t, (DWORD)(t >> 32)};
    SYSTEMTIME st;
    FileTimeToSystemTime(&ft, &st);
    return st;
}
static const ULONGLONG kMinute = 600000000ULL, kDay = 864000000000ULL;

inline std::wstring FmtTime(const SYSTEMTIME& st) {
    wchar_t b[64];
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, b, 64);
    return b;
}
inline std::wstring FmtDate(const SYSTEMTIME& st, const wchar_t* pattern) {
    wchar_t b[96];
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, pattern, b, 96, nullptr);
    return b;
}
inline std::wstring LongDate(const SYSTEMTIME& st) { return FmtDate(st, L"dddd, d MMMM yyyy"); }

inline std::wstring Offset(long long minutes) {
    if (minutes == 0) return L"same time as here";
    long long m = minutes < 0 ? -minutes : minutes;
    std::wstring s = std::to_wstring(m / 60) + L" h";
    if (m % 60) s += L" " + std::to_wstring(m % 60) + L" min";
    return s + (minutes > 0 ? L" ahead" : L" behind");
}

// Local wall time in a zone (nullptr = this PC) <-> UTC.
inline bool ZoneFromUtc(const SYSTEMTIME& utc, const ZoneName* z, SYSTEMTIME& out) {
    if (!z) return SystemTimeToTzSpecificLocalTime(nullptr, &utc, &out) != 0;
    DYNAMIC_TIME_ZONE_INFORMATION d;
    return GetZone(z->key, d) && SystemTimeToTzSpecificLocalTimeEx(&d, &utc, &out);
}
inline bool ZoneToUtc(const SYSTEMTIME& local, const ZoneName* z, SYSTEMTIME& out) {
    if (!z) return TzSpecificLocalTimeToSystemTime(nullptr, &local, &out) != 0;
    DYNAMIC_TIME_ZONE_INFORMATION d;
    return GetZone(z->key, d) && TzSpecificLocalTimeToSystemTimeEx(&d, &local, &out);
}

// "10", "10am", "10 pm", "10:30", "22:15", "noon", "midnight". Consumes from the front of `s`.
inline bool ParseClock(std::wstring& s, int& h, int& m) {
    s = TrimW(s);
    if (StartsWith(s, L"noon", &s)) return h = 12, m = 0, true;
    if (StartsWith(s, L"midnight", &s)) return h = 0, m = 0, true;
    size_t i = 0;
    auto num = [&](int maxDigits) {
        int v = 0, d = 0;
        while (i < s.size() && iswdigit(s[i]) && d < maxDigits) v = v * 10 + (s[i++] - L'0'), d++;
        return d ? v : -1;
    };
    h = num(2);
    if (h < 0) return false;
    m = 0;
    bool colon = false;
    if (i < s.size() && (s[i] == L':' || s[i] == L'.')) {
        i++;
        m = num(2);
        if (m < 0 || m > 59) return false;
        colon = true;
    }
    size_t j = i;
    while (j < s.size() && s[j] == L' ') j++;
    std::wstring rest = s.substr(j);
    bool ampm = false;
    for (const wchar_t* pm : {L"pm", L"p.m.", L"p"}) {
        size_t n = wcslen(pm);
        if (rest.compare(0, n, pm) == 0 && (rest.size() == n || !iswalpha(rest[n]))) {
            if (h < 1 || h > 12) return false;
            if (h != 12) h += 12;
            j += n, ampm = true;
            break;
        }
    }
    if (!ampm)
        for (const wchar_t* am : {L"am", L"a.m.", L"a"}) {
            size_t n = wcslen(am);
            if (rest.compare(0, n, am) == 0 && (rest.size() == n || !iswalpha(rest[n]))) {
                if (h < 1 || h > 12) return false;
                if (h == 12) h = 0;
                j += n, ampm = true;
                break;
            }
        }
    if (!ampm && !colon) return false;  // a bare "10" is too ambiguous
    if (h > 23) return false;
    s = TrimW(s.substr(j));
    return true;
}

// ---- Dates --------------------------------------------------------------------------------------

inline int MonthFromName(const std::wstring& w) {
    static const wchar_t* names[] = {L"january", L"february", L"march", L"april", L"may", L"june", L"july",
                                     L"august", L"september", L"october", L"november", L"december"};
    if (w.size() < 3) return 0;
    for (int i = 0; i < 12; i++)
        if (w == names[i] || (w.size() >= 3 && std::wstring(names[i]).compare(0, w.size(), w) == 0 &&
                              (w.size() == 3 || w == names[i] || (w.size() == 4 && w == std::wstring(names[i]).substr(0, 4)))))
            return i + 1;
    return 0;
}

inline SYSTEMTIME Today() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    st.wHour = st.wMinute = st.wSecond = st.wMilliseconds = 0;
    return st;
}

inline bool ValidDate(int y, int m, int d) {
    if (y < 1601 || y > 30827 || m < 1 || m > 12 || d < 1) return false;
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int dm = days[m - 1] + (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0));
    return d <= dm;
}

inline SYSTEMTIME MakeDate(int y, int m, int d) {
    SYSTEMTIME st = {};
    st.wYear = (WORD)y, st.wMonth = (WORD)m, st.wDay = (WORD)d;
    return FromTicks(ToTicks(st));  // fills in the weekday
}

// Parses a whole string as a date. `future` picks next year when no year is given and the date
// has already passed this year ("days until 5 jan").
inline bool ParseDate(const std::wstring& raw, SYSTEMTIME& out, bool future) {
    std::wstring s = TrimW(Lower(raw));
    SYSTEMTIME t = Today();
    if (s == L"today") return out = t, true;
    if (s == L"tomorrow") return out = FromTicks(ToTicks(t) + kDay), true;
    if (s == L"yesterday") return out = FromTicks(ToTicks(t) - kDay), true;
    int y = 0, m = 0, d = 0;
    struct Named {
        const wchar_t* n;
        int m, d;
    };
    static const Named named[] = {{L"christmas", 12, 25}, {L"xmas", 12, 25}, {L"christmas eve", 12, 24},
                                  {L"new year", 1, 1}, {L"new years", 1, 1}, {L"new year's day", 1, 1},
                                  {L"new years eve", 12, 31}, {L"new year's eve", 12, 31}, {L"halloween", 10, 31},
                                  {L"valentines", 2, 14}, {L"valentine's day", 2, 14}, {L"valentines day", 2, 14}};
    for (auto& n : named)
        if (s == n.n) m = n.m, d = n.d, future = true;
    if (!m) {
        // Split into words and numbers.
        std::vector<std::wstring> w;
        std::wstring cur;
        for (wchar_t c : s) {
            if (c == L' ' || c == L',' || c == L'/' || c == L'-' || c == L'.') {
                if (!cur.empty()) w.push_back(cur), cur.clear();
            } else cur += c;
        }
        if (!cur.empty()) w.push_back(cur);
        if (w.empty() || w.size() > 3) return false;
        auto isNum = [](const std::wstring& x) {
            std::wstring n = x;
            for (const wchar_t* suf : {L"st", L"nd", L"rd", L"th"})
                if (n.size() > 2 && n.compare(n.size() - 2, 2, suf) == 0) n.resize(n.size() - 2);
            if (n.empty()) return -1;
            for (wchar_t c : n)
                if (!iswdigit(c)) return -1;
            return _wtoi(n.c_str());
        };
        std::vector<int> nums;
        int month = 0;
        for (auto& x : w) {
            int n = isNum(x);
            if (n >= 0) nums.push_back(n);
            else if (int mm = MonthFromName(x)) {
                if (month) return false;
                month = mm;
            } else return false;
        }
        if (month) {
            if (nums.empty() || nums.size() > 2) return false;
            m = month;
            for (int n : nums) {
                if (n > 31) y = n;
                else if (!d) d = n;
                else return false;
            }
            if (!d) return false;
        } else {
            if (nums.size() != 3) return false;  // all-number dates need a year: 25/12/2026, 2026-12-25
            if (nums[0] > 31) y = nums[0], m = nums[1], d = nums[2];
            else {
                wchar_t fmt[32] = {};
                GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SSHORTDATE, fmt, 32);
                bool monthFirst = towlower(fmt[0]) == L'm';
                if (monthFirst) m = nums[0], d = nums[1];
                else d = nums[0], m = nums[1];
                y = nums[2];
                if (y < 100) y += 2000;
            }
        }
    }
    if (!y) {
        y = t.wYear;
        if (future && ValidDate(y, m, d) && ToTicks(MakeDate(y, m, d)) < ToTicks(t)) y++;
    }
    if (!ValidDate(y, m, d)) return false;
    out = MakeDate(y, m, d);
    return true;
}

inline SYSTEMTIME AddMonths(SYSTEMTIME st, int months) {
    int total = st.wYear * 12 + (st.wMonth - 1) + months;
    int y = total / 12, m = total % 12 + 1, d = st.wDay;
    while (!ValidDate(y, m, d) && d > 28) d--;
    SYSTEMTIME r = MakeDate(y, m, d);
    r.wHour = st.wHour, r.wMinute = st.wMinute;
    return FromTicks(ToTicks(r));
}

enum class Unit { None, Minute, Hour, Day, Week, Month, Year };
inline Unit ParseUnit(const std::wstring& w) {
    static const std::pair<const wchar_t*, Unit> u[] = {
        {L"min", Unit::Minute}, {L"mins", Unit::Minute}, {L"minute", Unit::Minute}, {L"minutes", Unit::Minute},
        {L"h", Unit::Hour}, {L"hr", Unit::Hour}, {L"hrs", Unit::Hour}, {L"hour", Unit::Hour}, {L"hours", Unit::Hour},
        {L"d", Unit::Day}, {L"day", Unit::Day}, {L"days", Unit::Day}, {L"w", Unit::Week}, {L"wk", Unit::Week},
        {L"wks", Unit::Week}, {L"week", Unit::Week}, {L"weeks", Unit::Week}, {L"month", Unit::Month},
        {L"months", Unit::Month}, {L"mo", Unit::Month}, {L"y", Unit::Year}, {L"yr", Unit::Year},
        {L"yrs", Unit::Year}, {L"year", Unit::Year}, {L"years", Unit::Year}};
    for (auto& p : u)
        if (w == p.first) return p.second;
    return Unit::None;
}

inline SYSTEMTIME Shift(SYSTEMTIME st, long long n, Unit u) {
    switch (u) {
        case Unit::Minute: return FromTicks(ToTicks(st) + n * kMinute);
        case Unit::Hour: return FromTicks(ToTicks(st) + n * 60 * kMinute);
        case Unit::Day: return FromTicks(ToTicks(st) + n * kDay);
        case Unit::Week: return FromTicks(ToTicks(st) + n * 7 * kDay);
        case Unit::Month: return AddMonths(st, (int)n);
        case Unit::Year: return AddMonths(st, (int)n * 12);
        default: return st;
    }
}

// "3 weeks" -> (3, Week)
inline bool ParseSpan(const std::wstring& s, long long& n, Unit& u) {
    std::wstring t = TrimW(s);
    size_t i = 0;
    while (i < t.size() && iswdigit(t[i])) i++;
    if (!i) {
        if (StartsWith(t, L"a ") || StartsWith(t, L"an ")) n = 1, i = t.find(L' ');
        else return false;
    } else {
        n = _wtoi64(t.substr(0, i).c_str());
    }
    u = ParseUnit(TrimW(t.substr(i)));
    return u != Unit::None;
}

inline std::wstring Relative(long long days) {
    if (days == 0) return L"today";
    if (days == 1) return L"tomorrow";
    if (days == -1) return L"yesterday";
    return days > 0 ? L"in " + std::to_wstring(days) + L" days" : std::to_wstring(-days) + L" days ago";
}

inline long long DaysBetween(const SYSTEMTIME& a, const SYSTEMTIME& b) {
    SYSTEMTIME x = a, y = b;
    x.wHour = x.wMinute = x.wSecond = x.wMilliseconds = 0;
    y.wHour = y.wMinute = y.wSecond = y.wMilliseconds = 0;
    return ((long long)ToTicks(y) - (long long)ToTicks(x)) / (long long)kDay;
}

inline Answer DateAnswer(const SYSTEMTIME& d, const std::wstring& context, bool withTime = false) {
    Answer a;
    a.section = L"Date";
    a.title = LongDate(d);
    if (withTime) a.title = FmtTime(d) + L"  ·  " + a.title;
    long long rel = DaysBetween(Today(), d);
    a.subtitle = context.empty() ? Relative(rel) : context + L"  ·  " + Relative(rel);
    a.copy = FmtDate(d, nullptr);
    return a;
}

// ---- Entry point --------------------------------------------------------------------------------

inline bool Evaluate(const std::wstring& input, Answer& a) {
    std::wstring s = TrimW(Lower(input));
    if (s.empty() || s.size() > 60) return false;
    SYSTEMTIME utcNow, here;
    GetSystemTime(&utcNow);
    GetLocalTime(&here);
    std::wstring rest;

    // World clock: "time in tokyo", "tokyo time", "what time is it in tokyo", "now in london"
    std::wstring zoneText;
    for (const wchar_t* p : {L"what time is it in ", L"what's the time in ", L"whats the time in ", L"time in ",
                             L"time at ", L"current time in ", L"now in ", L"clock "})
        if (StartsWith(s, p, &rest)) {
            zoneText = rest;
            break;
        }
    if (zoneText.empty() && s.size() > 5 && s.compare(s.size() - 5, 5, L" time") == 0) zoneText = s.substr(0, s.size() - 5);
    if (!zoneText.empty()) {
        bool local = false;
        const ZoneName* z = FindZone(zoneText, &local);
        if (z || local) {
            SYSTEMTIME t;
            if (!ZoneFromUtc(utcNow, z, t)) return false;
            long long diff = ((long long)ToTicks(t) - (long long)ToTicks(here)) / (long long)kMinute;
            a.section = L"World Clock";
            a.title = FmtTime(t);
            a.subtitle = std::wstring(z ? z->label : L"Here") + L"  ·  " + FmtDate(t, L"ddd d MMM") +
                         (z ? L"  ·  " + Offset(diff) : L"");
            a.copy = a.title;
            return true;
        }
    }

    // Time conversion: "10am pst to ist", "15:30 london in tokyo", "9pm sydney"
    {
        std::wstring t = s;
        int h, m;
        if (ParseClock(t, h, m) && !t.empty()) {
            std::wstring fromText = t, toText;
            for (const wchar_t* sep : {L" to ", L" in ", L" -> "}) {
                size_t at = t.rfind(sep);
                if (at != std::wstring::npos) {
                    fromText = t.substr(0, at);
                    toText = t.substr(at + wcslen(sep));
                    break;
                }
            }
            if (StartsWith(fromText, L"to ") || StartsWith(fromText, L"in ")) {  // "10am in tokyo" = there -> here
                fromText = fromText.substr(3);
            }
            bool fromLocal = false, toLocal = toText.empty();
            const ZoneName* from = FindZone(fromText, &fromLocal);
            const ZoneName* to = toText.empty() ? nullptr : FindZone(toText, &toLocal);
            if ((from || fromLocal) && (to || toLocal) && from != to) {
                SYSTEMTIME baseDay;  // today in the source zone
                if (!ZoneFromUtc(utcNow, from, baseDay)) return false;
                baseDay.wHour = (WORD)h, baseDay.wMinute = (WORD)m, baseDay.wSecond = baseDay.wMilliseconds = 0;
                SYSTEMTIME utc, dst;
                if (!ZoneToUtc(baseDay, from, utc) || !ZoneFromUtc(utc, to, dst)) return false;
                std::wstring fromLabel = from ? from->label : L"here", toLabel = to ? to->label : L"here";
                a.section = L"World Clock";
                a.title = FmtTime(dst) + L"  " + (to ? to->label : L"here");
                long long dd = DaysBetween(baseDay, dst);
                std::wstring dayNote = dd == 0 ? L"" : dd > 0 ? L"  ·  next day" : L"  ·  previous day";
                a.subtitle = FmtTime(baseDay) + L" " + fromLabel + L"  →  " + toLabel + dayNote;
                a.copy = FmtTime(dst);
                return true;
            }
        }
    }

    // Date maths
    if (s == L"now") {
        Answer d = DateAnswer(here, L"", true);
        d.title = FmtTime(here) + L"  ·  " + LongDate(here);
        d.subtitle = L"Now";
        a = d;
        return true;
    }
    for (const wchar_t* p : {L"days until ", L"days till ", L"days to ", L"how many days until ",
                             L"how many days till ", L"how long until ", L"countdown to "})
        if (StartsWith(s, p, &rest)) {
            SYSTEMTIME d;
            if (!ParseDate(rest, d, true)) return false;
            long long n = DaysBetween(Today(), d);
            a.section = L"Date";
            a.title = std::to_wstring(n) + (n == 1 ? L" day" : L" days");
            if (n >= 14) a.title += L"  (" + std::to_wstring(n / 7) + L" weeks, " + std::to_wstring(n % 7) + L" days)";
            a.subtitle = L"until " + LongDate(d);
            a.copy = std::to_wstring(n);
            return true;
        }
    for (const wchar_t* p : {L"days since ", L"how many days since ", L"how long since "})
        if (StartsWith(s, p, &rest)) {
            SYSTEMTIME d;
            if (!ParseDate(rest, d, false)) return false;
            long long n = DaysBetween(d, Today());
            a.section = L"Date";
            a.title = std::to_wstring(n) + (n == 1 ? L" day" : L" days");
            a.subtitle = L"since " + LongDate(d);
            a.copy = std::to_wstring(n);
            return true;
        }
    for (const wchar_t* p : {L"what day is ", L"what day was ", L"which day is ", L"day of "})
        if (StartsWith(s, p, &rest)) {
            SYSTEMTIME d;
            if (!ParseDate(rest, d, false)) return false;
            a = DateAnswer(d, L"");
            return true;
        }
    // "in 3 weeks", "3 weeks from now", "10 days ago", "30 days from today"
    if (StartsWith(s, L"in ", &rest)) {
        long long n;
        Unit u;
        if (ParseSpan(rest, n, u)) {
            bool clock = u == Unit::Minute || u == Unit::Hour;
            a = DateAnswer(Shift(clock ? here : Today(), n, u), L"", clock);
            return true;
        }
    }
    for (const wchar_t* suf : {L" from now", L" from today", L" later", L" ago", L" before today", L" earlier"}) {
        size_t n = wcslen(suf);
        if (s.size() > n && s.compare(s.size() - n, n, suf) == 0) {
            long long k;
            Unit u;
            if (!ParseSpan(s.substr(0, s.size() - n), k, u)) return false;
            bool back = wcscmp(suf, L" ago") == 0 || wcscmp(suf, L" before today") == 0 || wcscmp(suf, L" earlier") == 0;
            bool clock = u == Unit::Minute || u == Unit::Hour;
            a = DateAnswer(Shift(clock ? here : Today(), back ? -k : k, u), L"", clock);
            return true;
        }
    }
    // "<date> + 30 days", "today - 2 weeks"
    for (wchar_t op : {L'+', L'-'}) {
        size_t at = s.rfind(op);
        if (at == std::wstring::npos || at == 0) continue;
        std::wstring left = TrimW(s.substr(0, at)), right = TrimW(s.substr(at + 1));
        long long n;
        Unit u;
        SYSTEMTIME d;
        bool clock = false;
        if (!ParseSpan(right, n, u)) continue;
        if (left == L"now") d = here, clock = true;
        else if (!ParseDate(left, d, false)) continue;
        a = DateAnswer(Shift(d, op == L'+' ? n : -n, u), L"", clock);
        return true;
    }
    // A bare date or day word: "25 december 2027", "christmas", "tomorrow"
    {
        SYSTEMTIME d;
        bool hasLetter = false;
        for (wchar_t c : s) hasLetter |= iswalpha(c) != 0;
        bool hasDigit = false;
        for (wchar_t c : s) hasDigit |= iswdigit(c) != 0;
        bool word = s == L"today" || s == L"tomorrow" || s == L"yesterday" || s == L"christmas" || s == L"xmas" ||
                    s == L"halloween" || s == L"new year" || s == L"new years eve";
        if ((word || (hasDigit && (hasLetter || s.find_first_of(L"/-") != std::wstring::npos))) &&
            ParseDate(s, d, word && s != L"today" && s != L"yesterday")) {
            a = DateAnswer(d, L"");
            return true;
        }
    }
    return false;
}

}  // namespace When
