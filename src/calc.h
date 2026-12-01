// Calculator engine adapted from "Spotlight Launcher" Windhawk mod by David Ravelo (MIT license).
#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <cmath>
#include <cwctype>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <algorithm>
// ===== Inline calculator engine =====
// A small self-contained arithmetic evaluator (tokenizer + recursive-descent parser). It is
// never fed to another interpreter: it only recognises numbers, the four operations, powers,
// percentages, factorials, a fixed set of functions and a few constants, so it is safe to run
// on whatever the user types. Detection is strict (the whole string must parse and look like
// maths) to avoid matching ordinary app names that merely contain numbers or symbols.
namespace Calc {

struct Locale {
    wchar_t decimal = L'.';
    wchar_t group = L',';
    bool grouping = true;
};

inline Locale SystemLocale() {
    Locale l;
    wchar_t buf[8] = {};
    if (GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, buf, ARRAYSIZE(buf)) > 1) {
        l.decimal = buf[0];
    }
    int n = GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, buf, ARRAYSIZE(buf));
    if (n > 1) {
        l.group = buf[0];
    } else {
        l.grouping = false;
    }
    if (l.group == l.decimal) {
        l.grouping = false;
    }
    return l;
}

enum class Status { NotMath, Ok, Error };

struct Result {
    Status status = Status::NotMath;
    double value = 0.0;
    std::wstring error;
    // When set, the caller shows this text instead of formatting `value` (unit results, base
    // conversions). It is not parseable by the evaluator, so `insertable` holds the plain form.
    std::wstring display;
    std::wstring insertable;
    // The input was just a constant such as "pi" or "ans". App matches take priority over it.
    bool loneConstant = false;
};

// Values supplied by the host: the previous result, so "ans" can be reused.
struct Context {
    bool hasAns = false;
    double ans = 0.0;
};

// A unit: canonical symbol for display, the dimension it belongs to, and the affine transform to
// and from the dimension's base unit (base = value * factor + offset).
struct UnitDef {
    const wchar_t* name;
    const wchar_t* sym;
    int dim;
    double factor;
    double offset;
};

// Dimensions (must match the `dim` field of the table below).
enum {
    DIM_LENGTH = 0,
    DIM_MASS,
    DIM_TIME,
    DIM_DATA,
    DIM_VOLUME,
    DIM_SPEED,
    DIM_AREA,
    DIM_ANGLE,
    DIM_PRESSURE,
    DIM_ENERGY,
    DIM_POWER,
    DIM_TEMP,
};

inline const std::vector<UnitDef>& UnitTable() {
    static const std::vector<UnitDef> t = {
        // ---- length (base: metre) ----
        {L"nm", L"nm", DIM_LENGTH, 1e-9, 0}, {L"um", L"µm", DIM_LENGTH, 1e-6, 0},
        {L"mm", L"mm", DIM_LENGTH, 1e-3, 0}, {L"cm", L"cm", DIM_LENGTH, 1e-2, 0},
        {L"dm", L"dm", DIM_LENGTH, 0.1, 0},  {L"m", L"m", DIM_LENGTH, 1, 0},
        {L"km", L"km", DIM_LENGTH, 1000, 0}, {L"in", L"in", DIM_LENGTH, 0.0254, 0},
        {L"inch", L"in", DIM_LENGTH, 0.0254, 0}, {L"ft", L"ft", DIM_LENGTH, 0.3048, 0},
        {L"foot", L"ft", DIM_LENGTH, 0.3048, 0}, {L"yd", L"yd", DIM_LENGTH, 0.9144, 0},
        {L"yard", L"yd", DIM_LENGTH, 0.9144, 0}, {L"mi", L"mi", DIM_LENGTH, 1609.344, 0},
        {L"mile", L"mi", DIM_LENGTH, 1609.344, 0}, {L"nmi", L"nmi", DIM_LENGTH, 1852, 0},
        // ---- mass (base: kilogram) ----
        {L"mg", L"mg", DIM_MASS, 1e-6, 0}, {L"g", L"g", DIM_MASS, 1e-3, 0},
        {L"kg", L"kg", DIM_MASS, 1, 0},    {L"t", L"t", DIM_MASS, 1000, 0},
        {L"tonne", L"t", DIM_MASS, 1000, 0}, {L"lb", L"lb", DIM_MASS, 0.45359237, 0},
        {L"lbs", L"lb", DIM_MASS, 0.45359237, 0}, {L"pound", L"lb", DIM_MASS, 0.45359237, 0},
        {L"oz", L"oz", DIM_MASS, 0.028349523125, 0}, {L"ounce", L"oz", DIM_MASS, 0.028349523125, 0},
        {L"st", L"st", DIM_MASS, 6.35029318, 0}, {L"stone", L"st", DIM_MASS, 6.35029318, 0},
        // ---- time (base: second) ----
        {L"ns", L"ns", DIM_TIME, 1e-9, 0}, {L"us", L"µs", DIM_TIME, 1e-6, 0},
        {L"ms", L"ms", DIM_TIME, 1e-3, 0}, {L"s", L"s", DIM_TIME, 1, 0},
        {L"sec", L"s", DIM_TIME, 1, 0},    {L"second", L"s", DIM_TIME, 1, 0},
        {L"min", L"min", DIM_TIME, 60, 0}, {L"minute", L"min", DIM_TIME, 60, 0},
        {L"h", L"h", DIM_TIME, 3600, 0},   {L"hr", L"h", DIM_TIME, 3600, 0},
        {L"hour", L"h", DIM_TIME, 3600, 0}, {L"day", L"d", DIM_TIME, 86400, 0},
        {L"week", L"wk", DIM_TIME, 604800, 0}, {L"year", L"yr", DIM_TIME, 31557600, 0},
        // ---- data (base: byte) ----
        {L"bit", L"bit", DIM_DATA, 0.125, 0}, {L"byte", L"B", DIM_DATA, 1, 0},
        {L"kb", L"kB", DIM_DATA, 1000, 0},  {L"mb", L"MB", DIM_DATA, 1e6, 0},
        {L"gb", L"GB", DIM_DATA, 1e9, 0},   {L"tb", L"TB", DIM_DATA, 1e12, 0},
        {L"pb", L"PB", DIM_DATA, 1e15, 0},  {L"kib", L"KiB", DIM_DATA, 1024, 0},
        {L"mib", L"MiB", DIM_DATA, 1048576, 0}, {L"gib", L"GiB", DIM_DATA, 1073741824.0, 0},
        {L"tib", L"TiB", DIM_DATA, 1099511627776.0, 0},
        // ---- volume (base: litre) ----
        {L"ml", L"mL", DIM_VOLUME, 1e-3, 0}, {L"cl", L"cL", DIM_VOLUME, 1e-2, 0},
        {L"dl", L"dL", DIM_VOLUME, 0.1, 0},  {L"l", L"L", DIM_VOLUME, 1, 0},
        {L"liter", L"L", DIM_VOLUME, 1, 0},  {L"litre", L"L", DIM_VOLUME, 1, 0},
        {L"m3", L"m³", DIM_VOLUME, 1000, 0}, {L"gal", L"gal", DIM_VOLUME, 3.785411784, 0},
        {L"gallon", L"gal", DIM_VOLUME, 3.785411784, 0}, {L"qt", L"qt", DIM_VOLUME, 0.946352946, 0},
        {L"pt", L"pt", DIM_VOLUME, 0.473176473, 0}, {L"cup", L"cup", DIM_VOLUME, 0.2365882365, 0},
        {L"floz", L"fl oz", DIM_VOLUME, 0.0295735295625, 0},
        // ---- speed (base: metre/second) ----
        {L"mps", L"m/s", DIM_SPEED, 1, 0}, {L"kph", L"km/h", DIM_SPEED, 1000.0 / 3600, 0},
        {L"kmh", L"km/h", DIM_SPEED, 1000.0 / 3600, 0}, {L"mph", L"mph", DIM_SPEED, 0.44704, 0},
        {L"knot", L"kn", DIM_SPEED, 1000.0 / 3600 * 1.852, 0}, {L"fps", L"ft/s", DIM_SPEED, 0.3048, 0},
        // ---- area (base: square metre) ----
        {L"m2", L"m²", DIM_AREA, 1, 0}, {L"km2", L"km²", DIM_AREA, 1e6, 0},
        {L"cm2", L"cm²", DIM_AREA, 1e-4, 0}, {L"ha", L"ha", DIM_AREA, 10000, 0},
        {L"acre", L"ac", DIM_AREA, 4046.8564224, 0}, {L"sqm", L"m²", DIM_AREA, 1, 0},
        {L"sqft", L"ft²", DIM_AREA, 0.09290304, 0},
        // ---- angle (base: radian) ----
        {L"rad", L"rad", DIM_ANGLE, 1, 0}, {L"deg", L"°", DIM_ANGLE, 3.14159265358979323846 / 180, 0},
        {L"degree", L"°", DIM_ANGLE, 3.14159265358979323846 / 180, 0},
        {L"grad", L"grad", DIM_ANGLE, 3.14159265358979323846 / 200, 0},
        {L"turn", L"turn", DIM_ANGLE, 6.28318530717958647692, 0},
        // ---- pressure (base: pascal) ----
        {L"pa", L"Pa", DIM_PRESSURE, 1, 0}, {L"kpa", L"kPa", DIM_PRESSURE, 1000, 0},
        {L"mpa", L"MPa", DIM_PRESSURE, 1e6, 0}, {L"bar", L"bar", DIM_PRESSURE, 1e5, 0},
        {L"atm", L"atm", DIM_PRESSURE, 101325, 0}, {L"psi", L"psi", DIM_PRESSURE, 6894.757293168, 0},
        {L"mmhg", L"mmHg", DIM_PRESSURE, 133.322387415, 0}, {L"torr", L"Torr", DIM_PRESSURE, 133.322368421, 0},
        // ---- energy (base: joule) ----
        {L"j", L"J", DIM_ENERGY, 1, 0}, {L"kj", L"kJ", DIM_ENERGY, 1000, 0},
        {L"cal", L"cal", DIM_ENERGY, 4.184, 0}, {L"kcal", L"kcal", DIM_ENERGY, 4184, 0},
        {L"wh", L"Wh", DIM_ENERGY, 3600, 0}, {L"kwh", L"kWh", DIM_ENERGY, 3.6e6, 0},
        {L"ev", L"eV", DIM_ENERGY, 1.602176634e-19, 0}, {L"btu", L"BTU", DIM_ENERGY, 1055.05585262, 0},
        // ---- power (base: watt) ----
        {L"w", L"W", DIM_POWER, 1, 0}, {L"kw", L"kW", DIM_POWER, 1000, 0},
        {L"hp", L"hp", DIM_POWER, 745.6998715823, 0},
        // ---- temperature (base: kelvin) ----
        {L"c", L"°C", DIM_TEMP, 1, 273.15}, {L"celsius", L"°C", DIM_TEMP, 1, 273.15},
        {L"f", L"°F", DIM_TEMP, 5.0 / 9, 459.67 * 5.0 / 9}, {L"fahrenheit", L"°F", DIM_TEMP, 5.0 / 9, 459.67 * 5.0 / 9},
        {L"k", L"K", DIM_TEMP, 1, 0}, {L"kelvin", L"K", DIM_TEMP, 1, 0},
    };
    return t;
}

namespace detail {

enum class Tk { Num, Ident, Op, LP, RP, End };

struct Token {
    Tk kind = Tk::End;
    double num = 0.0;
    bool exponent = false;
    std::wstring id;
    wchar_t op = 0;
};

struct Value {
    double v = 0.0;
    bool percent = false;
};

inline bool IsDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }
// Value of a hex/base digit, or -1.
inline int DigitVal(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}
inline bool IsAlpha(wchar_t c) {
    return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
}
inline bool IsAlnum(wchar_t c) { return IsAlpha(c) || IsDigit(c); }

inline bool IsConstant(const std::wstring& id, double& out) {
    if (id == L"pi") { out = 3.14159265358979323846; return true; }
    if (id == L"e") { out = 2.71828182845904523536; return true; }
    if (id == L"tau") { out = 6.28318530717958647692; return true; }
    if (id == L"phi") { out = 1.61803398874989484820; return true; }
    if (id == L"\u03c0") { out = 3.14159265358979323846; return true; }
    return false;
}

inline bool IsKeyword(const std::wstring& id) {
    return id == L"mod" || id == L"of";
}

inline bool IsFunction(const std::wstring& id) {
    static const wchar_t* const kFuncs[] = {
        L"sqrt", L"cbrt", L"abs", L"round", L"floor", L"ceil", L"trunc",
        L"sign", L"sin",  L"cos",  L"tan", L"asin",  L"acos", L"atan",
        L"sinh", L"cosh", L"tanh", L"log",   L"ln",   L"log2", L"exp",
        L"fact",
    };
    for (const wchar_t* f : kFuncs) {
        if (id == f) return true;
    }
    return false;
}

inline bool ParseCleanDecimal(const std::wstring& s, double& out) {
    size_t i = 0;
    bool neg = false;
    if (i < s.size() && (s[i] == L'-' || s[i] == L'+')) {
        neg = s[i] == L'-';
        i++;
    }
    double v = 0.0;
    bool any = false;
    while (i < s.size() && IsDigit(s[i])) {
        v = v * 10.0 + (s[i] - L'0');
        any = true;
        i++;
    }
    if (i < s.size() && s[i] == L'.') {
        i++;
        double scale = 0.1;
        while (i < s.size() && IsDigit(s[i])) {
            v += (s[i] - L'0') * scale;
            scale *= 0.1;
            any = true;
            i++;
        }
    }
    if (!any || i != s.size()) return false;
    out = neg ? -v : v;
    return true;
}

inline int CountChar(const std::wstring& s, wchar_t c) {
    int n = 0;
    for (wchar_t x : s) {
        if (x == c) n++;
    }
    return n;
}

// A run of digits/separators is interpreted with the user's decimal and grouping characters.
// A single separator that is not the decimal character is treated as the decimal only when it
// is not a plain thousands group (i.e. not exactly three digits after it).
inline bool ParseNumberLiteral(const std::wstring& run, const Locale& loc, double& out) {
    wchar_t dec = loc.decimal;
    wchar_t alt = (dec == L'.') ? L',' : L'.';

    int decCount = CountChar(run, dec);
    int altCount = CountChar(run, alt);

    bool altIsDecimal = false;
    if (decCount == 0 && altCount > 0) {
        if (altCount >= 2) {
            altIsDecimal = false;
        } else {
            size_t p = run.find(alt);
            size_t before = p;
            size_t after = run.size() - p - 1;
            altIsDecimal = !(after == 3 && before >= 1 && before <= 3);
        }
    }

    std::wstring cleaned;
    bool hasDecimal = false;
    for (wchar_t c : run) {
        if (IsDigit(c)) {
            cleaned += c;
        } else if (c == dec) {
            if (hasDecimal) return false;
            cleaned += L'.';
            hasDecimal = true;
        } else if (c == alt) {
            if (altIsDecimal) {
                if (hasDecimal) return false;
                cleaned += L'.';
                hasDecimal = true;
            }
        } else {
            return false;
        }
    }
    if (cleaned.empty() || cleaned == L".") return false;
    return ParseCleanDecimal(cleaned, out);
}

// Maps typographic/Unicode look-alikes to the ASCII characters the lexer understands, so that
// expressions pasted from documents, messages or web pages (e.g. "5−3" with U+2212, "3×4",
// "6÷2", non-breaking spaces or full-width punctuation) still evaluate.
inline wchar_t NormalizeMathChar(wchar_t c) {
    switch (c) {
        case 0x00A0:  // no-break space
        case 0x2007:  // figure space
        case 0x2008:  // punctuation space
        case 0x2009:  // thin space
        case 0x202F:  // narrow no-break space
        case 0x205F:  // medium mathematical space
        case 0x3000:  // ideographic space
            return L' ';
        case 0x2212:  // minus sign
        case 0x2013:  // en dash
        case 0x2014:  // em dash
        case 0x2011:  // non-breaking hyphen
        case 0xFE63:  // small hyphen-minus
        case 0xFF0D:  // full-width hyphen-minus
        case 0x2216:  // set minus
            return L'-';
        case 0x00D7:  // multiplication sign
        case 0x2217:  // asterisk operator
        case 0x22C5:  // dot operator
        case 0x00B7:  // middle dot
        case 0xFF0A:  // full-width asterisk
            return L'*';
        case 0x00F7:  // division sign
        case 0x2215:  // division slash
        case 0x2044:  // fraction slash
        case 0xFF0F:  // full-width solidus
            return L'/';
        case 0xFF0B:  // full-width plus
            return L'+';
        case 0xFF05:  // full-width percent
            return L'%';
        case 0xFF01:  // full-width exclamation
            return L'!';
        case 0xFF08:  // full-width left parenthesis
            return L'(';
        case 0xFF09:  // full-width right parenthesis
            return L')';
        case 0xFF3E:  // full-width circumflex
            return L'^';
        default:
            return c;
    }
}

struct Lexed {
    std::vector<Token> toks;
    bool ok = true;
    bool mathy = false;       // the input contains something that only makes sense as maths
    bool knownIdents = true;  // every word is a known function, keyword or constant
};

inline Lexed Lex(const std::wstring& in, const Locale& loc, bool hasAns = false) {
    Lexed out;
    bool sawKeyword = false;
    size_t i = 0;
    const size_t n = in.size();
    while (i < n) {
        wchar_t c = NormalizeMathChar(in[i]);
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
            i++;
            continue;
        }
        // Radix-prefixed integers: 0xFF, 0b1010, 0o17 (case-insensitive prefixes/digits).
        if (c == L'0' && i + 1 < n) {
            const wchar_t p = in[i + 1];
            const int base = (p == L'x' || p == L'X')   ? 16
                             : (p == L'b' || p == L'B') ? 2
                             : (p == L'o' || p == L'O') ? 8
                                                        : 0;
            if (base) {
                size_t j = i + 2;
                double val = 0.0;
                bool any = false;
                for (; j < n; ++j) {
                    const int d = DigitVal(in[j]);
                    if (d < 0 || d >= base) break;
                    val = val * base + d;
                    any = true;
                }
                if (any) {
                    Token t;
                    t.kind = Tk::Num;
                    t.num = val;
                    out.toks.push_back(t);
                    out.mathy = true;
                    i = j;
                    continue;
                }
            }
        }
        if (IsDigit(c) || ((c == loc.decimal || c == (loc.decimal == L'.' ? L',' : L'.')) &&
                           i + 1 < n && IsDigit(in[i + 1]))) {
            size_t start = i;
            while (i < n && (IsDigit(in[i]) || in[i] == L'.' || in[i] == L',')) i++;
            std::wstring run = in.substr(start, i - start);
            double val = 0.0;
            if (!ParseNumberLiteral(run, loc, val)) {
                out.ok = false;
                return out;
            }
            bool usedExp = false;
            if (i < n && (in[i] == L'e' || in[i] == L'E')) {
                size_t save = i;
                size_t j = i + 1;
                if (j < n && (in[j] == L'+' || in[j] == L'-')) j++;
                if (j < n && IsDigit(in[j])) {
                    while (j < n && IsDigit(in[j])) j++;
                    std::wstring es = in.substr(save + 1, j - save - 1);
                    double ev = 0.0;
                    if (ParseCleanDecimal(es, ev)) {
                        val *= std::pow(10.0, ev);
                        usedExp = true;
                        i = j;
                    }
                }
            }
            if (usedExp) out.mathy = true;
            Token t;
            t.kind = Tk::Num;
            t.num = val;
            t.exponent = usedExp;
            out.toks.push_back(t);
            continue;
        }
        if (IsAlpha(c)) {
            size_t start = i;
            while (i < n && IsAlnum(in[i])) i++;
            std::wstring id = in.substr(start, i - start);
            for (wchar_t& ch : id) {
                if (ch >= L'A' && ch <= L'Z') ch = (wchar_t)(ch - L'A' + L'a');
            }
            double cval = 0.0;
            bool isKw = IsKeyword(id);
            if (!IsFunction(id) && !isKw && !IsConstant(id, cval) && !(hasAns && id == L"ans")) {
                out.knownIdents = false;
            }
            if (isKw) sawKeyword = true;
            Token t;
            t.kind = Tk::Ident;
            t.id = id;
            out.toks.push_back(t);
            continue;
        }
        if (c == L'+' || c == L'-' || c == L'*' || c == L'/' || c == L'^' || c == L'%' ||
            c == L'!') {
            Token t;
            t.kind = Tk::Op;
            t.op = c;
            out.toks.push_back(t);
            out.mathy = true;
            i++;
            continue;
        }
        if (c == L'(') {
            Token t;
            t.kind = Tk::LP;
            out.toks.push_back(t);
            out.mathy = true;
            i++;
            continue;
        }
        if (c == L')') {
            Token t;
            t.kind = Tk::RP;
            out.toks.push_back(t);
            out.mathy = true;
            i++;
            continue;
        }
        out.ok = false;
        return out;
    }
    // "mod" / "of" only count as maths next to a number ("10 mod 3", "20 of 150"). Alone they are
    // just the start of a name ("Office", "Mod Organizer") and must not show an error card.
    if (sawKeyword) {
        for (const Token& tk : out.toks) {
            if (tk.kind == Tk::Num) { out.mathy = true; break; }
        }
    }
    Token end;
    end.kind = Tk::End;
    out.toks.push_back(end);
    return out;
}

struct Parser {
    const std::vector<Token>& t;
    size_t i = 0;
    bool ok = true;
    std::wstring err;
    Context ctx;

    explicit Parser(const std::vector<Token>& toks, const Context& c = Context{}) : t(toks), ctx(c) {}

    const Token& Cur() const { return t[i]; }
    void Adv() {
        if (i + 1 < t.size()) i++;
    }
    void Fail(const std::wstring& m) {
        if (ok) {
            ok = false;
            err = m;
        }
    }

    double Factorial(double x) {
        if (x < 0.0 || x != std::floor(x) || x > 170.0) {
            Fail(L"factorial is only defined for whole numbers 0-170");
            return 0.0;
        }
        double r = 1.0;
        for (int k = 2; k <= (int)x; k++) r *= k;
        return r;
    }

    double CallFunc(const std::wstring& id, double x) {
        if (id == L"sqrt") { if (x < 0) { Fail(L"square root of a negative number"); return 0; } return std::sqrt(x); }
        if (id == L"cbrt") return std::cbrt(x);
        if (id == L"abs") return std::fabs(x);
        if (id == L"round") return std::round(x);
        if (id == L"floor") return std::floor(x);
        if (id == L"ceil") return std::ceil(x);
        if (id == L"trunc") return std::trunc(x);
        if (id == L"sign") return (double)((x > 0) - (x < 0));
        if (id == L"sin") return std::sin(x);
        if (id == L"cos") return std::cos(x);
        if (id == L"tan") return std::tan(x);
        if (id == L"asin") { if (x < -1 || x > 1) { Fail(L"asin needs a value between -1 and 1"); return 0; } return std::asin(x); }
        if (id == L"acos") { if (x < -1 || x > 1) { Fail(L"acos needs a value between -1 and 1"); return 0; } return std::acos(x); }
        if (id == L"atan") return std::atan(x);
        if (id == L"sinh") return std::sinh(x);
        if (id == L"cosh") return std::cosh(x);
        if (id == L"tanh") return std::tanh(x);
        if (id == L"log") { if (x <= 0) { Fail(L"logarithm needs a positive value"); return 0; } return std::log10(x); }
        if (id == L"ln") { if (x <= 0) { Fail(L"logarithm needs a positive value"); return 0; } return std::log(x); }
        if (id == L"log2") { if (x <= 0) { Fail(L"logarithm needs a positive value"); return 0; } return std::log2(x); }
        if (id == L"exp") return std::exp(x);
        if (id == L"fact") return Factorial(x);
        Fail(L"unknown function");
        return 0.0;
    }

    Value ParsePrimary() {
        Value r;
        const Token& c = Cur();
        if (c.kind == Tk::Num) {
            r.v = c.num;
            Adv();
            return r;
        }
        if (c.kind == Tk::LP) {
            Adv();
            r = ParseExpr();
            if (Cur().kind != Tk::RP) {
                Fail(L"missing closing parenthesis");
                return r;
            }
            Adv();
            return r;
        }
        if (c.kind == Tk::Ident) {
            std::wstring id = c.id;
            Adv();
            if (Cur().kind == Tk::LP) {
                Adv();
                Value a = ParseExpr();
                if (Cur().kind != Tk::RP) {
                    Fail(L"missing closing parenthesis");
                    return r;
                }
                Adv();
                r.v = CallFunc(id, a.v);
                return r;
            }
            double cv = 0.0;
            if (IsConstant(id, cv)) {
                r.v = cv;
                return r;
            }
            if (id == L"ans" && ctx.hasAns) {
                r.v = ctx.ans;
                return r;
            }
            Fail(L"unexpected name");
            return r;
        }
        Fail(L"unexpected symbol");
        return r;
    }

    Value ParsePostfix() {
        Value r = ParsePrimary();
        while (Cur().kind == Tk::Op && (Cur().op == L'%' || Cur().op == L'!')) {
            wchar_t op = Cur().op;
            Adv();
            if (op == L'%') {
                r.v = r.v / 100.0;
                r.percent = true;
            } else {
                r.v = Factorial(r.v);
                r.percent = false;
            }
        }
        return r;
    }

    Value ParsePower() {
        Value base = ParsePostfix();
        if (Cur().kind == Tk::Op && Cur().op == L'^') {
            Adv();
            Value ex = ParseUnary();
            Value r;
            r.v = std::pow(base.v, ex.v);
            r.percent = false;
            return r;
        }
        return base;
    }

    Value ParseUnary() {
        if (Cur().kind == Tk::Op && (Cur().op == L'+' || Cur().op == L'-')) {
            wchar_t op = Cur().op;
            Adv();
            Value u = ParseUnary();
            u.v = (op == L'-') ? -u.v : u.v;
            u.percent = false;
            return u;
        }
        return ParsePower();
    }

    Value ParseTerm() {
        Value left = ParseUnary();
        while (true) {
            const Token& c = Cur();
            bool isMul = c.kind == Tk::Op && (c.op == L'*' || c.op == L'/');
            bool isWord = c.kind == Tk::Ident && IsKeyword(c.id);
            if (!isMul && !isWord) break;
            wchar_t op = isMul ? c.op : 0;
            std::wstring word = isMul ? L"" : c.id;
            Adv();
            Value right = ParseUnary();
            if (isMul) {
                if (op == L'*') {
                    left.v = left.v * right.v;
                } else {
                    if (right.v == 0.0) Fail(L"division by zero");
                    left.v = left.v / right.v;
                }
            } else if (word == L"mod") {
                if (right.v == 0.0) Fail(L"division by zero");
                left.v = std::fmod(left.v, right.v);
            } else {
                left.v = left.v * right.v;  // "20% of 150"
            }
            left.percent = false;
        }
        return left;
    }

    Value ParseExpr() {
        Value left = ParseTerm();
        while (Cur().kind == Tk::Op && (Cur().op == L'+' || Cur().op == L'-')) {
            wchar_t op = Cur().op;
            Adv();
            Value right = ParseTerm();
            // "100 + 15%" adds 15% of the left side; otherwise a percentage is already a fraction.
            double rhs = right.percent ? left.v * right.v : right.v;
            left.v = (op == L'+') ? left.v + rhs : left.v - rhs;
            left.percent = false;
        }
        return left;
    }
};

}  // namespace detail

// Core expression evaluation. `requireMathy` is false for the numeric part of a conversion, where
// a bare number (e.g. "10" in "10 km to miles") must still evaluate.
inline Result EvalCore(const std::wstring& input, const Locale& loc, const Context& ctx,
                       bool requireMathy) {
    Result res;
    detail::Lexed lx = detail::Lex(input, loc, ctx.hasAns);
    if (!lx.ok) return res;
    if (!lx.knownIdents) return res;

    // Count tokens and detect a lone constant. A single well-known constant with two or more
    // letters ("pi", "tau", "phi", "ans") is a calculation by itself, so typing it shows its
    // value. Single letters are excluded so that "e" still searches normally.
    const detail::Token* only = nullptr;
    size_t count = 0;
    for (const auto& t : lx.toks) {
        if (t.kind == detail::Tk::End) continue;
        only = &t;
        ++count;
    }
    if (count == 0) return res;
    bool loneConstant = false;
    if (count == 1 && only->kind == detail::Tk::Ident) {
        double cv = 0.0;
        loneConstant = only->id.size() >= 2 &&
                       (detail::IsConstant(only->id, cv) || (ctx.hasAns && only->id == L"ans"));
    }
    if (requireMathy && !lx.mathy && !loneConstant) return res;

    detail::Parser p(lx.toks, ctx);
    detail::Value v = p.ParseExpr();
    if (!p.ok) {
        res.status = Status::Error;
        res.error = p.err;
        return res;
    }
    if (p.Cur().kind != detail::Tk::End) {
        res.status = Status::Error;
        res.error = L"could not read the whole expression";
        return res;
    }
    if (!std::isfinite(v.v)) {
        res.status = Status::Error;
        res.error = L"result is not a finite number";
        return res;
    }
    res.status = Status::Ok;
    res.value = v.v;
    res.loneConstant = loneConstant;
    return res;
}

inline std::wstring Format(double v, const Locale& loc);  // defined below

// ===== Unit / numeric-base conversions ("<value> to <target>") =====

inline std::vector<std::wstring> SplitWords(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t ch : s) {
        wchar_t c = detail::NormalizeMathChar(ch);
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else {
            if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

inline std::wstring JoinWords(const std::vector<std::wstring>& w, int a, int b) {
    std::wstring s;
    for (int i = a; i < b; ++i) {
        if (!s.empty()) s += L' ';
        s += w[i];
    }
    return s;
}

inline const UnitDef* FindUnit(const std::wstring& word) {
    const auto& t = UnitTable();
    for (const auto& u : t) {
        if (word == u.name) return &u;
    }
    if (word.size() > 1 && word.back() == L's') {  // plural
        const std::wstring sing = word.substr(0, word.size() - 1);
        for (const auto& u : t) {
            if (sing == u.name) return &u;
        }
    }
    return nullptr;
}

inline int BaseTargetOf(const std::wstring& w) {
    if (w == L"hex" || w == L"hexadecimal") return 16;
    if (w == L"bin" || w == L"binary") return 2;
    if (w == L"oct" || w == L"octal") return 8;
    if (w == L"dec" || w == L"decimal") return 10;
    return 0;
}

// Rank of a byte-based data unit (0 = byte, 1 = kilo, ... 5 = peta). `isBinNamed` is true for the
// explicit binary names (KiB, MiB, ...). "bit" is deliberately excluded: the decimal/binary
// ambiguity is about byte multiples, so bit conversions stay as a single value.
inline bool DataRank(const std::wstring& name, int& rank, bool& isBinNamed) {
    isBinNamed = false;
    if (name == L"byte") { rank = 0; return true; }
    if (name == L"kb") { rank = 1; return true; }
    if (name == L"mb") { rank = 2; return true; }
    if (name == L"gb") { rank = 3; return true; }
    if (name == L"tb") { rank = 4; return true; }
    if (name == L"pb") { rank = 5; return true; }
    if (name == L"kib") { rank = 1; isBinNamed = true; return true; }
    if (name == L"mib") { rank = 2; isBinNamed = true; return true; }
    if (name == L"gib") { rank = 3; isBinNamed = true; return true; }
    if (name == L"tib") { rank = 4; isBinNamed = true; return true; }
    return false;
}

// Values at or beyond 2^64 do not fit the unsigned conversion below (undefined behaviour).
inline bool FitsInBase(double v) { return std::isfinite(v) && std::fabs(v) < 18446744073709551616.0; }

inline std::wstring FormatInBase(double v, int base) {
    if (!FitsInBase(v)) return L"";
    const bool neg = v < 0;
    unsigned long long u = (unsigned long long)(neg ? -v : v);
    static const wchar_t* const kDigits = L"0123456789ABCDEF";
    std::wstring s;
    do {
        s.push_back(kDigits[u % base]);
        u /= base;
    } while (u);
    std::reverse(s.begin(), s.end());
    const wchar_t* prefix = (base == 16) ? L"0x" : (base == 2) ? L"0b" : (base == 8) ? L"0o" : L"";
    return std::wstring(neg ? L"-" : L"") + prefix + s;
}

// Handles "<value> [unit] (to|as) <unit-or-base>". Returns true when it consumed the input (even
// to report an error), false to let normal expression evaluation try instead.
inline bool TryConversion(const std::wstring& input, const Locale& loc, const Context& ctx,
                          Result& out) {
    const std::vector<std::wstring> w = SplitWords(input);
    if (w.size() < 3) return false;
    int k = -1;
    for (size_t idx = 1; idx + 1 < w.size(); ++idx) {
        if (w[idx] == L"to" || w[idx] == L"as") { k = (int)idx; break; }
    }
    if (k < 0 || k + 2 != (int)w.size()) return false;  // right side must be a single word
    const std::wstring target = w[k + 1];

    // Numeric base target.
    if (const int base = BaseTargetOf(target)) {
        const Result l = EvalCore(JoinWords(w, 0, k), loc, ctx, /*requireMathy=*/false);
        if (l.status != Status::Ok) return false;
        if (l.value != std::floor(l.value) || !std::isfinite(l.value)) {
            out.status = Status::Error;
            out.error = L"a base conversion needs a whole number";
            return true;
        }
        if (!FitsInBase(l.value)) {
            out.status = Status::Error;
            out.error = L"the number is too large for a base conversion";
            return true;
        }
        out.status = Status::Ok;
        out.value = l.value;
        out.display = FormatInBase(l.value, base);
        out.insertable = out.display;
        return true;
    }

    // Unit target.
    const UnitDef* dst = FindUnit(target);
    if (!dst) return false;

    const int last = k - 1;
    const UnitDef* src = FindUnit(w[last]);
    std::wstring glueNum;
    if (!src) {
        // "10km" was kept as one word: split it into the number and the unit.
        size_t cut = std::wstring::npos;
        for (size_t p = 0; p < w[last].size(); ++p) {
            if (w[last][p] >= L'a' && w[last][p] <= L'z') { cut = p; break; }
        }
        if (cut != std::wstring::npos && cut > 0) {
            const UnitDef* s2 = FindUnit(w[last].substr(cut));
            if (s2) { src = s2; glueNum = w[last].substr(0, cut); }
        }
    }
    if (!src) return false;

    std::wstring left = JoinWords(w, 0, last);
    if (!glueNum.empty()) {
        if (!left.empty()) left += L' ';
        left += glueNum;
    }
    const Result l = EvalCore(left, loc, ctx, /*requireMathy=*/false);
    if (l.status != Status::Ok) return false;
    if (src->dim != dst->dim) {
        out.status = Status::Error;
        out.error = std::wstring(L"cannot convert ") + src->sym + L" to " + dst->sym;
        return true;
    }

    // Data sizes are ambiguous: "GB" can mean 10^9 (decimal) or 2^30 (binary). Rather than ask the
    // user to choose, show both interpretations of the same target unit. The primary value follows
    // the naming convention the user typed (GiB/MiB -> binary, GB/MB -> decimal).
    if (src->dim == DIM_DATA && dst->dim == DIM_DATA) {
        int rs = 0, rd = 0;
        bool binS = false, binD = false;
        if (DataRank(src->name, rs, binS) && DataRank(dst->name, rd, binD)) {
            const double dres = l.value * std::pow(1000.0, rs - rd);
            const double bres = l.value * std::pow(1024.0, rs - rd);
            const bool primaryBin = binS && binD;
            const double prim = primaryBin ? bres : dres;
            const double other = primaryBin ? dres : bres;
            const std::wstring ps = Format(prim, loc);
            out.status = Status::Ok;
            out.value = prim;
            out.insertable = ps;
            out.display = ps + L" " + dst->sym;
            if (other != prim) {
                out.display += (primaryBin ? L"  (decimal " : L"  (binary ") + Format(other, loc) +
                                L" " + dst->sym + L")";
            }
            return true;
        }
    }

    const double baseVal = l.value * src->factor + src->offset;
    const double conv = (baseVal - dst->offset) / dst->factor;
    out.status = Status::Ok;
    out.value = conv;
    out.display = Format(conv, loc) + L" " + dst->sym;
    out.insertable = Format(conv, loc);
    return true;
}

inline Result Evaluate(const std::wstring& input, const Locale& loc = SystemLocale(),
                       const Context& ctx = Context{}) {
    Result res;
    if (TryConversion(input, loc, ctx, res)) return res;
    return EvalCore(input, loc, ctx, /*requireMathy=*/true);
}

namespace detail {

inline std::wstring GroupInt(const std::wstring& digits, const Locale& loc) {
    bool neg = !digits.empty() && digits[0] == L'-';
    std::wstring d = neg ? digits.substr(1) : digits;
    if (!loc.grouping || d.size() <= 3) return digits;
    std::wstring out;
    int count = 0;
    for (int i = (int)d.size() - 1; i >= 0; --i) {
        out.push_back(d[i]);
        if (++count % 3 == 0 && i > 0) out.push_back(loc.group);
    }
    std::reverse(out.begin(), out.end());
    return neg ? L"-" + out : out;
}

}  // namespace detail

// Formats a value for display: no trailing zeros, thousands grouped and the decimal separator
// taken from the user's Windows locale.
inline std::wstring Format(double v, const Locale& loc) {
    if (!std::isfinite(v)) return L"-";

    bool integral =
        std::fabs(v) < 1e15 && std::fabs(v - std::round(v)) < 1e-9 * std::max(1.0, std::fabs(v));
    if (integral) {
        long long iv = (long long)std::llround(v);
        wchar_t buf[32] = {};
        swprintf(buf, ARRAYSIZE(buf), L"%lld", iv);
        return detail::GroupInt(buf, loc);
    }

    wchar_t buf[64] = {};
    swprintf(buf, ARRAYSIZE(buf), L"%.12g", v);
    std::wstring s = buf;

    std::wstring mant = s;
    std::wstring exp;
    size_t epos = s.find_first_of(L"eE");
    if (epos != std::wstring::npos) {
        mant = s.substr(0, epos);
        exp = s.substr(epos);
    }

    std::wstring ip = mant;
    std::wstring fp;
    size_t dot = mant.find(L'.');
    if (dot != std::wstring::npos) {
        ip = mant.substr(0, dot);
        fp = mant.substr(dot + 1);
    }
    std::wstring out = detail::GroupInt(ip, loc);
    if (!fp.empty()) {
        out += loc.decimal;
        out += fp;
    }
    out += exp;
    return out;
}

}  // namespace Calc
