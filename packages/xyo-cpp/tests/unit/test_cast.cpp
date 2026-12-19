// xyo-cpp: cast/jsnum/string/list のユニットテスト。
// refs/scratch-vm/test/unit/util_cast.js の移植 + ES エッジケース。
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>

#include "core/cast.hpp"
#include "core/jsnum.hpp"
#include "core/slist.hpp"
#include "core/sstr.hpp"
#include "rt/runtime_helpers.hpp"

using namespace xyo;

static int g_checks = 0, g_fail = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { ++g_checks; \
    if (!((a) == (b))) { ++g_fail; \
    std::printf("FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); } } while (0)

static Value s(std::string_view sv) {
    if (sv.empty()) return Value::emptyStr();
    return Value::string(SStr::fromUtf8(sv));
}
static Value n(double d) { return Value::num(d); }
static Value b(bool x) { return Value::boolean(x); }
static double tn(Value v) { return cast::toNumber(v); }
static std::string ts(Value v) { return SStr::toUtf8(cast::toString(v)); }
static bool tb(Value v) { return cast::toBoolean(v); }

static void test_toNumber() {
    CHECK_EQ(tn(n(0)), 0);
    CHECK_EQ(tn(n(1)), 1);
    CHECK_EQ(tn(n(3.14)), 3.14);
    CHECK_EQ(tn(n(std::nan(""))), 0);
    CHECK_EQ(tn(s("0")), 0);
    CHECK_EQ(tn(s("1")), 1);
    CHECK_EQ(tn(s("3.14")), 3.14);
    CHECK_EQ(tn(s("0.1e10")), 1000000000);
    CHECK_EQ(tn(s("foobar")), 0);
    CHECK_EQ(tn(b(true)), 1);
    CHECK_EQ(tn(b(false)), 0);
    CHECK_EQ(tn(s("true")), 0);
    CHECK_EQ(tn(s("false")), 0);
    CHECK_EQ(tn(Value::nan()), 0);
    // ES Number() の追加ケース
    CHECK_EQ(tn(s("0x10")), 16);
    CHECK_EQ(tn(s("0b11")), 3);
    CHECK_EQ(tn(s("0o17")), 15);
    CHECK_EQ(tn(s("-0x10")), 0);          // 符号は10進のみ → NaN → 0
    CHECK_EQ(tn(s("Infinity")), std::numeric_limits<double>::infinity());
    CHECK_EQ(tn(s("-Infinity")), -std::numeric_limits<double>::infinity());
    CHECK_EQ(tn(s("inf")), 0);           // 'inf' は NaN → 0
    CHECK_EQ(tn(s("nan")), 0);
    CHECK_EQ(tn(s("")), 0);
    CHECK_EQ(tn(s(" ")), 0);
    CHECK_EQ(tn(s(" \t\n ")), 0);
    CHECK_EQ(tn(s("  42  ")), 42);
    CHECK_EQ(tn(s(".5")), 0.5);
    CHECK_EQ(tn(s("5.")), 5);
    CHECK_EQ(tn(s("5.e3")), 5000);
    CHECK_EQ(tn(s(".e3")), 0);
    CHECK_EQ(tn(s("1e")), 0);
    CHECK_EQ(tn(s("+42")), 42);
    CHECK_EQ(tn(s("1e-324")), 0);         // V8 と同じく 0 に丸め
    CHECK_EQ(tn(s("4.9e-324")), 5e-324);  // 最小非正規数に丸め
    CHECK_EQ(tn(s("1e400")), std::numeric_limits<double>::infinity());
    CHECK_EQ(tn(s("9007199254740993")), 9007199254740992.0);
    CHECK_EQ(tn(s("0,5")), 0);            // カンマは小数点ではない

    // Exact short radix decoding and the unchanged long-radix fallback.
    CHECK_EQ(jsnum::toNumber(u"0xFFFFFFFFFFFFF"), 4503599627370495.0);
    CHECK_EQ(jsnum::toNumber(u"0o77777777777777777"), 2251799813685247.0);
    CHECK_EQ(jsnum::toNumber(u"0b11111111111111111111111111111111111111111111111111111"),
             9007199254740991.0);
    CHECK_EQ(jsnum::toNumber(u"0x20000000000000"), 9007199254740992.0);
    CHECK_EQ(jsnum::toNumber(u"0x20000000000001"), 9007199254740992.0);
    CHECK_EQ(jsnum::toNumber(u"0x00000000000000"), 0.0);
    CHECK_EQ(jsnum::toNumber(u"0b00000101"), 5.0);
    CHECK_EQ(jsnum::toNumber(u"0O777"), 511.0);
    CHECK(std::isnan(jsnum::toNumber(u"0b102")));
    CHECK(std::isnan(jsnum::toNumber(u"0o89")));
    CHECK(std::isnan(jsnum::toNumber(u"-0x10")));
}

static void test_digit_string_cache() {
    // Test the cold and cached paths separately, including the numeric
    // comparison state. In particular "0" must be state 1, not a
    // non-numeric/whitespace zero (state 3).
    for (char16_t digit = u'0'; digit <= u'9'; ++digit) {
        SStr* str = SStr::create(std::u16string_view(&digit, 1));
        Value value = Value::string(str);
        CHECK_EQ(str->loadNumState(), 0u);
        const double expected = static_cast<double>(digit - u'0');
        CHECK_EQ(cast::toNumber(value), expected);
        CHECK_EQ(str->loadNumState(), 1u);
        CHECK_EQ(str->loadNumCache(), expected);
        CHECK_EQ(cast::toNumberOrNaN(value), expected);
        CHECK_EQ(cast::toNumber(value), expected);
    }

    // The sign and digit can be parsed without flattening the string or
    // visiting the general parser. Preserve the signed-zero bit exactly.
    for (char16_t sign : {u'+', u'-'}) {
        for (char16_t digit = u'0'; digit <= u'9'; ++digit) {
            const char16_t chars[2] = {sign, digit};
            SStr* str = SStr::create(std::u16string_view(chars, 2));
            const Value value = Value::string(str);
            const double magnitude = static_cast<double>(digit - u'0');
            const double expected = sign == u'-' ? -magnitude : magnitude;
            CHECK_EQ(str->loadNumState(), 0u);
            CHECK(std::bit_cast<uint64_t>(cast::toNumber(value)) ==
                  std::bit_cast<uint64_t>(expected));
            CHECK_EQ(str->loadNumState(), 1u);
            CHECK(std::bit_cast<uint64_t>(str->loadNumCache()) ==
                  std::bit_cast<uint64_t>(expected));
            CHECK(std::bit_cast<uint64_t>(cast::toNumberOrNaN(value)) ==
                  std::bit_cast<uint64_t>(expected));
        }
    }

    // Non-digit one-character strings retain their original cache states.
    SStr* invalid = SStr::create(u"x");
    CHECK_EQ(cast::toNumber(Value::string(invalid)), 0.0);
    CHECK_EQ(invalid->loadNumState(), 2u);
    SStr* space = SStr::create(u" ");
    CHECK_EQ(cast::toNumber(Value::string(space)), 0.0);
    CHECK_EQ(space->loadNumState(), 3u);
    // Preserve historical special treatment of ASCII TAB.
    SStr* tab = SStr::create(u"\t");
    CHECK_EQ(cast::toNumber(Value::string(tab)), 0.0);
    CHECK_EQ(tab->loadNumState(), 1u);

    for (std::u16string_view whitespace :
         {std::u16string_view(u"\n"), std::u16string_view(u"\u3000"),
          std::u16string_view(u"\uFEFF")}) {
        SStr* str = SStr::create(whitespace);
        CHECK_EQ(cast::toNumber(Value::string(str)), 0.0);
        CHECK_EQ(str->loadNumState(), 3u);
    }
    for (std::u16string_view invalidLiteral :
         {std::u16string_view(u"\u200B"), std::u16string_view(u"\uFF19"),
          std::u16string_view(u".")}) {
        SStr* str = SStr::create(invalidLiteral);
        const Value value = Value::string(str);
        CHECK_EQ(cast::toNumber(value), 0.0);
        CHECK(std::isnan(cast::toNumberOrNaN(value)));
        CHECK_EQ(str->loadNumState(), 2u);
    }

    // Single-character and signed-digit cons strings must retain their
    // unflattened shape after numeric conversion.
    {
        Gc::DeferCollect defer;
        SStr* digitRope = sstrCons(SStr::create(u""), SStr::create(u"7"));
        CHECK(digitRope->isCons());
        CHECK(digitRope->body == nullptr);
        CHECK_EQ(cast::toNumber(Value::string(digitRope)), 7.0);
        CHECK_EQ(digitRope->loadNumState(), 1u);
        CHECK(digitRope->body == nullptr);

        SStr* signedRope = sstrCons(SStr::create(u"-"), SStr::create(u"0"));
        CHECK(signedRope->isCons());
        CHECK(signedRope->body == nullptr);
        CHECK(std::bit_cast<uint64_t>(
                  cast::toNumber(Value::string(signedRope))) ==
              std::bit_cast<uint64_t>(-0.0));
        CHECK_EQ(signedRope->loadNumState(), 1u);
        CHECK(signedRope->body == nullptr);
    }
}

#if defined(XYO_JIT)
extern "C" double xyo_to_num(uint64_t);

static void test_jit_toNumber() {
    const Value inputs[] = {
        n(0), n(-0.0), n(3.14), n(-42.5),
        n(std::numeric_limits<double>::infinity()),
        n(-std::numeric_limits<double>::infinity()),
        n(std::numeric_limits<double>::quiet_NaN()),
        Value::nan(), b(false), b(true), Value::emptyStr(),
        Value::string(nullptr), Value::undefined(),
        Value::color(25, 127, 201),
        s("123"), s("-00042"), s(" 12.5 "), s("NaN"),
        s(" "), s("0x10"), s("Infinity"), s("-Infinity"),
        s("1e400"), s("-0"), s("9007199254740993"),
        s("4.9e-324"), s("hello"), s("1e3"),
        Value::string(SStr::create(u""))
    };
    // Test cold strings, cached numbers, cached NaN and cached whitespace;
    // compare exact bits to retain IEEE signed zero and infinities.
    for (Value input : inputs) {
        // Invoke the JIT helper FIRST so the test covers an uncached
        // heap string. The reference conversion may then hit the cache.
        const uint64_t first =
            std::bit_cast<uint64_t>(xyo_to_num(input.bits));
        const uint64_t expected =
            std::bit_cast<uint64_t>(cast::toNumber(input));
        CHECK(first == expected);
        for (int repeat = 0; repeat < 3; ++repeat)
            CHECK(std::bit_cast<uint64_t>(xyo_to_num(input.bits)) == expected);
    }
}
#endif

static void test_toBoolean() {
    CHECK_EQ(tb(n(0)), false);
    CHECK_EQ(tb(n(1)), true);
    CHECK_EQ(tb(n(3.14)), true);
    CHECK_EQ(tb(n(-0.0)), false);
    CHECK_EQ(tb(n(std::nan(""))), false);
    CHECK_EQ(tb(Value::nan()), false);
    CHECK_EQ(tb(s("0")), false);
    CHECK_EQ(tb(s("1")), true);
    CHECK_EQ(tb(s("3.14")), true);
    CHECK_EQ(tb(s("0.1e10")), true);
    CHECK_EQ(tb(s("foobar")), true);
    CHECK_EQ(tb(s("false")), false);
    CHECK_EQ(tb(s("FALSE")), false);
    CHECK_EQ(tb(s("False")), false);
    CHECK_EQ(tb(s("falsE")), false);
    CHECK_EQ(tb(s("falsee")), true);
    CHECK_EQ(tb(s("")), false);
    CHECK_EQ(tb(b(true)), true);
    CHECK_EQ(tb(b(false)), false);
}

static void test_toString() {
    CHECK_EQ(ts(n(0)), "0");
    CHECK_EQ(ts(n(1)), "1");
    CHECK_EQ(ts(n(3.14)), "3.14");
    CHECK_EQ(ts(n(-0.0)), "0");
    CHECK_EQ(ts(n(std::nan(""))), "NaN");
    CHECK_EQ(ts(Value::nan()), "NaN");
    CHECK_EQ(ts(n(std::numeric_limits<double>::infinity())), "Infinity");
    CHECK_EQ(ts(n(-std::numeric_limits<double>::infinity())), "-Infinity");
    CHECK_EQ(ts(n(1e21)), "1e+21");
    CHECK_EQ(ts(n(1e20)), "100000000000000000000");
    CHECK_EQ(ts(n(1e-6)), "0.000001");
    CHECK_EQ(ts(n(1e-7)), "1e-7");
    CHECK_EQ(ts(n(5e-324)), "5e-324");
    CHECK_EQ(ts(n(123.456)), "123.456");
    CHECK_EQ(ts(n(0.3)), "0.3");
    CHECK_EQ(ts(n(0.30000000000000004)), "0.30000000000000004");
    CHECK_EQ(ts(n(123456789012345680.0)), "123456789012345680");
    CHECK_EQ(ts(n(1e15)), "1000000000000000");
    CHECK_EQ(ts(n(1e15 + 0.5)), "1000000000000000.5");
    CHECK_EQ(ts(n(1.0 / 3)), "0.3333333333333333");
    CHECK_EQ(ts(n(1.7976931348623157e308)), "1.7976931348623157e+308");
    CHECK_EQ(ts(s("foobar")), "foobar");
    CHECK_EQ(ts(s("0.1e10")), "0.1e10");
    CHECK_EQ(ts(b(true)), "true");
    CHECK_EQ(ts(b(false)), "false");
    CHECK_EQ(ts(Value::emptyStr()), "");
}

static void test_common_string_cache() {
    const Value inputs[] = {
        Value::emptyStr(), Value::boolean(true),
        Value::boolean(false), Value::undefined()
    };
    const std::u16string_view expected[] = {
        u"", u"true", u"false", u"undefined"
    };
    SStr* shared[4];
    for (size_t i = 0; i < 4; ++i) {
        shared[i] = cast::toString(inputs[i]);
        CHECK(shared[i] != nullptr);
        CHECK(shared[i]->view() == expected[i]);
        for (int j = 0; j < 100; ++j)
            CHECK(cast::toString(inputs[i]) == shared[i]);
        if (i > 0) {
            auto stringValue = cast::toStringValue(inputs[i]);
            CHECK(stringValue.isString());
            CHECK(stringValue.asStrPtr() == shared[i]);
        }
    }

    // A process-wide singleton must remain valid after collecting, even
    // when there are no other Scratch references to the string.
    Gc::get().collect();
    for (size_t i = 0; i < 4; ++i) {
        CHECK(cast::toString(inputs[i]) == shared[i]);
        CHECK(shared[i]->view() == expected[i]);
    }
    // The compact Value::emptyStr tag stays the same; only its cast result
    // is backed by a shared (rooted) SStr.
    CHECK(cast::toStringValue(Value::emptyStr()) == Value::emptyStr());
}

static void test_compare() {
    auto cmp = [](Value a, Value b) { return cast::compare(a, b); };
    CHECK_EQ(cmp(n(0), n(0)), 0);
    CHECK(cmp(n(1), n(0)) > 0);
    CHECK(cmp(n(0), n(1)) < 0);
    CHECK_EQ(cmp(n(1), n(1)), 0);
    CHECK_EQ(cmp(s("0"), s("0")), 0);
    CHECK_EQ(cmp(s("0.1e10"), s("1000000000")), 0);
    CHECK_EQ(cmp(s("foobar"), s("FOOBAR")), 0);
    CHECK(cmp(s("dog"), s("cat")) > 0);
    CHECK_EQ(cmp(b(true), b(true)), 0);
    CHECK(cmp(b(true), b(false)) > 0);
    CHECK(cmp(b(false), b(true)) < 0);
    // isNotActuallyZero 関連: "" / " " は 0 と比較しても「0 ではない」
    CHECK(cmp(s(""), n(0)) != 0);
    CHECK(cmp(s(" "), n(0)) != 0);
    CHECK_EQ(cmp(s("\t"), n(0)), 0);   // タブは 0 扱い（scratch-www 互換）
    CHECK_EQ(cmp(s(""), s("")), 0);
    CHECK(cmp(s(""), n(1)) != 0);
    // Infinity 同士
    CHECK_EQ(cmp(n(std::numeric_limits<double>::infinity()),
                 n(std::numeric_limits<double>::infinity())), 0);
    CHECK_EQ(cmp(n(-std::numeric_limits<double>::infinity()),
                 n(-std::numeric_limits<double>::infinity())), 0);
    CHECK(cmp(n(std::numeric_limits<double>::infinity()),
              n(-std::numeric_limits<double>::infinity())) > 0);
    // NaN vs NaN → 文字列比較 "nan"=="nan" → 0
    CHECK_EQ(cmp(Value::nan(), Value::nan()), 0);
    CHECK_EQ(cmp(Value::nan(), s("NaN")), 0);
    // "10" vs "9" → 数値比較 10>9
    CHECK(cmp(s("10"), s("9")) > 0);
    // "abc" vs "abd" → 文字列比較
    CHECK(cmp(s("abc"), s("abd")) < 0);
    // String numeric-cache states must preserve Scratch's lexical-zero rule,
    // including after a prior arithmetic conversion seeded the cache.
    const std::vector<Value> operands{
        n(-0.0), n(0), n(1), n(-2), n(1e308),
        n(std::numeric_limits<double>::infinity()),
        n(-std::numeric_limits<double>::infinity()), Value::nan(),
        b(false), b(true), Value::emptyStr(), Value::undefined(),
        s("0"), s("00"), s("  "), s("\t"), s(" \t "),
        s("1"), s("01"), s("1e3"), s("Infinity"),
        s("+Infinity"), s("-Infinity"), s("infinity"),
        s("hello"), s("HELLO"), s("NaN"), s("nan"),
        s("false"), s("FALSE"), s("7"), s("9"), s("0x10"),
        Value::color(0, 0, 0), Value::color(255, 0, 0),
    };
    // Reference implementation: preserve the original Scratch-vm translation
    // independently of the optimized numericCompareOperand state handling.
    auto originalCmp = [](Value a, Value b) -> double {
        double x = cast::toNumberOrNaN(a);
        double y = cast::toNumberOrNaN(b);
        if (x == 0 && cast::isNotActuallyZero(a))
            x = std::numeric_limits<double>::quiet_NaN();
        else if (y == 0 && cast::isNotActuallyZero(b))
            y = std::numeric_limits<double>::quiet_NaN();
        if (std::isnan(x) || std::isnan(y))
            return compareStringsCaseInsensitive(cast::toString(a),
                                                 cast::toString(b));
        if (std::isinf(x) && x == y) return 0.0;
        return x - y;
    };
    // Repeat after all strings have been cached, to cover both cold and hot.
    for (int pass = 0; pass < 2; ++pass) {
        for (Value a : operands) for (Value b : operands) {
            const double expected = originalCmp(a, b);
            const double actual = cmp(a, b);
            CHECK((actual < 0) == (expected < 0));
            CHECK((actual > 0) == (expected > 0));
            CHECK((actual == 0) == (expected == 0));
        }
    }
}

static void test_isInt() {
    CHECK_EQ(cast::isInt(n(0)), true);
    CHECK_EQ(cast::isInt(n(1)), true);
    CHECK_EQ(cast::isInt(n(0.0)), true);
    CHECK_EQ(cast::isInt(n(3.14)), false);
    CHECK_EQ(cast::isInt(n(std::nan(""))), true);
    CHECK_EQ(cast::isInt(s("0")), true);
    CHECK_EQ(cast::isInt(s("1")), true);
    CHECK_EQ(cast::isInt(s("0.0")), false);
    CHECK_EQ(cast::isInt(s("0.1e10")), false);
    CHECK_EQ(cast::isInt(s("3.14")), false);
    CHECK_EQ(cast::isInt(b(true)), true);
    CHECK_EQ(cast::isInt(b(false)), true);
}

static void test_composite_string_scans() {
    Gc::DeferCollect defer;
    SStr* digits = sstrCons(SStr::create(u"1234"), SStr::create(u"5678"));
    SStr* fractional = sstrCons(digits, SStr::create(u".9"));
    SStr* spaces = sstrCons(SStr::create(u"  "), SStr::create(u"  "));
    SStr* falseWord = sstrCons(SStr::create(u"Fa"), SStr::create(u"LsE"));
    const Value i = Value::string(digits);
    const Value f = Value::string(fractional);
    const Value w = Value::string(spaces);
    CHECK(cast::isInt(i));
    CHECK(!cast::isInt(f));
    CHECK(!cast::isWhiteSpace(i));
    CHECK(cast::isWhiteSpace(w));
    CHECK(cast::isNotActuallyZero(w));
    CHECK(!cast::isNotActuallyZero(i));
    CHECK(!cast::toBoolean(Value::string(falseWord)));
    CHECK(cast::toBoolean(i));
}

static void test_toListIndex() {
    using cast::LIST_ALL;
    using cast::LIST_INVALID;
    CHECK_EQ(cast::toListIndexD(n(1), 6, false), 1);
    CHECK_EQ(cast::toListIndexD(n(6), 6, false), 6);
    CHECK_EQ(cast::toListIndexD(n(-1), 6, false), LIST_INVALID);
    CHECK_EQ(cast::toListIndexD(n(0.1), 6, false), LIST_INVALID);
    CHECK_EQ(cast::toListIndexD(n(0), 6, false), LIST_INVALID);
    CHECK_EQ(cast::toListIndexD(n(7), 6, false), LIST_INVALID);
    CHECK_EQ(cast::toListIndexD(s("all"), 6, true), LIST_ALL);
    CHECK_EQ(cast::toListIndexD(s("all"), 6, false), LIST_INVALID);
    CHECK_EQ(cast::toListIndexD(s("last"), 6, false), 6);
    CHECK_EQ(cast::toListIndexD(s("last"), 0, false), LIST_INVALID);
    int r = cast::toListIndexD(s("random"), 6, false);
    CHECK(r >= 1 && r <= 6);
    CHECK_EQ(cast::toListIndexD(s("random"), 0, false), LIST_INVALID);
    r = cast::toListIndexD(s("any"), 6, false);
    CHECK(r >= 1 && r <= 6);
    CHECK_EQ(cast::toListIndexD(s("any"), 0, false), LIST_INVALID);
    // 数字文字列・特殊値
    CHECK_EQ(cast::toListIndexD(s("3"), 6, false), 3);
    CHECK_EQ(cast::toListIndexD(s("3.9"), 6, false), 3);   // floor
    CHECK_EQ(cast::toListIndexD(b(true), 6, false), 1);    // true→1
    // 0-based listIndex
    CHECK_EQ(cast::listIndex(n(1), 6), 0);
    CHECK_EQ(cast::listIndex(n(6), 6), 5);
    CHECK_EQ(cast::listIndex(n(0), 6), -1);
    CHECK_EQ(cast::listIndex(n(7), 6), -1);
    CHECK_EQ(cast::listIndex(n(1.9), 6), 0);              // trunc
    CHECK_EQ(cast::listIndex(s("last"), 6), 5);
    CHECK_EQ(cast::listIndex(s("abc"), 6), -1);
}

static void test_rt_math() {
    // mod: floored
    CHECK_EQ(rt::mod(5, 3), 2);
    CHECK_EQ(rt::mod(-5, 3), 1);
    CHECK_EQ(rt::mod(5, -3), -1);
    CHECK_EQ(rt::mod(-5, -3), -2);
    CHECK_EQ(rt::mod(0, 5), 0);
    CHECK(std::isnan(rt::mod(5, 0)));
    // tan: 特殊角
    CHECK_EQ(rt::tanDeg(90), std::numeric_limits<double>::infinity());
    CHECK_EQ(rt::tanDeg(270), -std::numeric_limits<double>::infinity());
    CHECK_EQ(rt::tanDeg(-90), -std::numeric_limits<double>::infinity());
    CHECK_EQ(rt::tanDeg(-270), std::numeric_limits<double>::infinity());
    CHECK_EQ(rt::tanDeg(0), 0);
    CHECK_EQ(rt::tanDeg(45), 1);
    CHECK_EQ(rt::tanDeg(450), std::numeric_limits<double>::infinity()); // 450%360=90
    // limitPrecision
    CHECK_EQ(rt::limitPrecision(3.0000000004), 3);
    CHECK_EQ(rt::limitPrecision(3.5), 3.5);
    CHECK_EQ(rt::limitPrecision(3.00000001), 3.00000001);
}

static void test_rt_compare() {
    using rt::compareEqual;
    using rt::compareLessThan;
    using rt::compareGreaterThan;
    CHECK(compareEqual(n(1), n(1)));
    CHECK(compareEqual(n(0), n(-0.0)));
    CHECK(compareEqual(s("abc"), s("ABC")));
    CHECK(compareEqual(Value::nan(), s("NaN")));       // NaN==NaN は文字列一致
    CHECK(!compareEqual(n(1), n(2)));
    CHECK(compareEqual(b(true), n(1)));
    CHECK(compareGreaterThan(n(2), n(1)));
    CHECK(compareLessThan(n(1), n(2)));
    CHECK(!compareGreaterThan(n(1), n(1)));
    CHECK(compareGreaterThan(s("b"), s("A")));         // "b">"a"
    CHECK(!compareLessThan(Value::nan(), n(0)));       // NaN: 文字列 "nan" vs "0"
    CHECK(compareGreaterThan(Value::nan(), n(0)));     // "nan" > "0"
}

static void test_rt_string() {
    CHECK_EQ(ts(rt::join(s("hello"), s(" world"))), "hello world");
    CHECK_EQ(ts(rt::join(n(1), n(2))), "12");
    CHECK_EQ(ts(rt::letterOf(n(1), s("abc"))), "a");
    CHECK_EQ(ts(rt::letterOf(n(3), s("abc"))), "c");
    CHECK_EQ(rt::letterOf(n(0), s("abc")).bits, Value::emptyStr().bits);
    CHECK_EQ(rt::letterOf(n(4), s("abc")).bits, Value::emptyStr().bits);
    CHECK_EQ(ts(rt::letterOf(n(1.9), s("abc"))), "a"); // charAt trunc
    CHECK_EQ(rt::strLength(s("hello")), 5);
    CHECK_EQ(rt::strLength(n(12345)), 5);
    CHECK(rt::strContains(s("hello world"), s("WORLD")));
    CHECK(rt::strContains(s("hello"), s("")));
    CHECK(!rt::strContains(s("hello"), s("xyz")));
    // 絵文字（サロゲートペア）: length は UTF-16 コードユニット数
    CHECK_EQ(rt::strLength(s("😀")), 2);   // U+1F600 → 2 units
    {
        Value ch = rt::letterOf(n(1), s("😀"));
        SStr* cs = ch.asStrPtr();
        CHECK(cs && cs->len == 1 && cs->data()[0] == 0xD83D);   // 上位サロゲートが返る
    }
}

static void test_rt_list() {
    auto* list = SList::create();
    list->push(n(10));
    list->push(s("abc"));
    list->push(b(true));
    CHECK_EQ(ts(rt::listGet(list, n(1))), "10");
    CHECK_EQ(ts(rt::listGet(list, n(2))), "abc");
    CHECK_EQ(rt::listGet(list, n(4)).bits, Value::emptyStr().bits);
    CHECK_EQ(ts(rt::listGet(list, s("last"))), "true");
    rt::listReplace(list, n(2), n(99));
    CHECK_EQ(ts(rt::listGet(list, n(2))), "99");
    rt::listInsert(list, n(2), s("ins"));
    CHECK_EQ(list->len, 4);
    CHECK_EQ(ts(rt::listGet(list, n(2))), "ins");
    rt::listDelete(list, n(2));
    CHECK_EQ(list->len, 3);
    CHECK(rt::listContains(list, n(99)));
    CHECK(rt::listContains(list, s("99")));        // 数値==文字列で一致
    CHECK(!rt::listContains(list, n(12345)));
    CHECK_EQ(rt::listIndexOf(list, n(99)), 2);
    CHECK_EQ(rt::listIndexOf(list, n(12345)), 0);
    CHECK_EQ(ts(rt::listContents(list)), "10 99 true");
    rt::listDelete(list, s("all"));
    CHECK_EQ(list->len, 0);
    // Numeric-only fast search and string/number coercion fallback.
    list->push(n(1));
    list->push(n(2));
    list->push(n(-0.0));
    CHECK(rt::listContains(list, n(2)));
    CHECK(!rt::listContains(list, n(1001)));
    CHECK(rt::listContains(list, n(0.0)));
    CHECK(rt::listContains(list, s("2")));
    CHECK_EQ(rt::listIndexOf(list, n(2)), 2);
    CHECK_EQ(rt::listIndexOf(list, n(1001)), 0);
    rt::listDeleteAll(list);
    // 1 文字要素のみ → join('')
    list->push(s("a"));
    list->push(s("b"));
    list->push(s("c"));
    CHECK_EQ(ts(rt::listContents(list)), "abc");
    // 数値 1 は typeof string ではない → join(' ') に切り替わる
    list->push(n(1));
    CHECK_EQ(ts(rt::listContents(list)), "a b c 1");
    // 2 文字要素が混ざる → join(' ')
    list->push(s("xy"));
    CHECK_EQ(ts(rt::listContents(list)), "a b c 1 xy");
}

// SIMD 走査（連続格納の数値リスト）の境界とタグ付き要素の混在。
// ブロック境界（2/4 要素）をまたぐヒット、タグ付き要素を挟んだ
// 文字列⇔数値の一致、-0、NaN、空リストを確認する。
static void test_rt_list_search_simd() {
    auto* list = SList::create();
    // 空
    CHECK(!rt::listContains(list, n(1)));
    CHECK_EQ(rt::listIndexOf(list, n(1)), 0);

    // 長い数値列: 各ブロック位置でヒットさせる
    for (int i = 1; i <= 17; ++i) list->push(n(i * 10));
    for (int i = 1; i <= 17; ++i) {
        CHECK_EQ(rt::listIndexOf(list, n(i * 10)), i);
        CHECK(rt::listContains(list, n(i * 10)));
    }
    CHECK_EQ(rt::listIndexOf(list, n(5)), 0);
    CHECK_EQ(rt::listIndexOf(list, n(-1)), 0);
    // 最後の要素・境界の前後
    CHECK_EQ(rt::listIndexOf(list, n(170)), 17);
    CHECK_EQ(rt::listIndexOf(list, n(160)), 16);

    // -0.0 は 0 と等しい（ビット比較ではなく値比較であること）
    auto* z = SList::create();
    z->push(n(1));
    z->push(n(0.0));
    CHECK_EQ(rt::listIndexOf(z, n(-0.0)), 2);
    CHECK(rt::listContains(z, n(-0.0)));

    // タグ付き要素（文字列）を挟んだ一致: 数値 3 は文字列 "3" とも一致し、
    // その手前のタグ付き要素は個別に比較される。
    auto* t = SList::create();
    t->push(s("1"));
    t->push(n(2));
    t->push(s("3"));
    t->push(n(4));
    CHECK_EQ(rt::listIndexOf(t, n(1)), 1);   // 文字列 "1" が数値 1 と一致
    CHECK_EQ(rt::listIndexOf(t, n(3)), 3);   // 文字列 "3"
    CHECK_EQ(rt::listIndexOf(t, n(4)), 4);
    CHECK(!rt::listContains(t, n(5)));
    // タグ付き要素の後ろの数値ヒットも正しい
    CHECK_EQ(rt::listIndexOf(t, s("2")), 2);

    // 真偽値エントリ
    auto* bl = SList::create();
    bl->push(b(true));
    bl->push(b(false));
    bl->push(n(7));
    CHECK_EQ(rt::listIndexOf(bl, n(7)), 3);
    CHECK_EQ(rt::listIndexOf(bl, b(true)), 1);

    // NaN ニードルは決して一致しない
    auto* nanList = SList::create();
    nanList->push(n(1));
    nanList->push(n(2));
    CHECK(!rt::listContains(nanList, n(std::nan(""))));
    CHECK_EQ(rt::listIndexOf(nanList, n(std::nan(""))), 0);
}

static void test_rgb() {
    auto c1 = cast::toRgbColorList(s("#ff8000"));
    CHECK_EQ(c1.r, 255); CHECK_EQ(c1.g, 128); CHECK_EQ(c1.b, 0);
    auto c2 = cast::toRgbColorList(s("#fff"));
    CHECK_EQ(c2.r, 255); CHECK_EQ(c2.g, 255); CHECK_EQ(c2.b, 255);
    auto c3 = cast::toRgbColorList(n(16777215));
    CHECK_EQ(c3.r, 255); CHECK_EQ(c3.g, 255); CHECK_EQ(c3.b, 255);
    auto c4 = cast::toRgbColorList(s("foobar"));
    CHECK_EQ(c4.r, 0); CHECK_EQ(c4.g, 0); CHECK_EQ(c4.b, 0);
    auto c5 = cast::toRgbColorList(s("#nothex"));
    CHECK_EQ(c5.r, 0); CHECK_EQ(c5.g, 0); CHECK_EQ(c5.b, 0);
    auto c6 = cast::toRgbColorList(n(0));
    CHECK_EQ(c6.r, 0); CHECK_EQ(c6.g, 0); CHECK_EQ(c6.b, 0);
    // 0x80010203 (a=128)
    auto c7 = cast::toRgbColorObject(s("0x80010203"));
    CHECK_EQ(c7.a, 128); CHECK_EQ(c7.r, 1); CHECK_EQ(c7.g, 2); CHECK_EQ(c7.b, 3);
}

static void test_case_insensitive() {
    // compareStringsCaseInsensitive
    CHECK_EQ(compareStringsCaseInsensitive(u"Hello", u"HELLO"), 0);
    CHECK(compareStringsCaseInsensitive(u"abc", u"ABD") < 0);
    CHECK(compareStringsCaseInsensitive(u"abd", u"ABC") > 0);
    // 非 ASCII: Ä/ä
    CHECK_EQ(compareStringsCaseInsensitive(u"ÄPFEL", u"äpfel"), 0);
    // トルコ İ → i + U+0307
    std::u16string lo = u16ToLower(u"İ");
    CHECK_EQ(lo.size(), 2);
    CHECK_EQ(lo[0], u'i');
    CHECK_EQ(lo[1], 0x0307);

    // AVX2/SSE フォールバック共通: 16/32 要素境界をまたぐ長い ASCII 列。
    std::u16string base;
    for (int i = 0; i < 160; ++i) base.push_back(char16_t('a' + i % 3));
    std::u16string upper = base;
    for (char16_t& c : upper) c = char16_t(c - 32);
    CHECK_EQ(compareStringsCaseInsensitive(base, upper), 0);
    for (size_t pos : {size_t(0), size_t(15), size_t(16), size_t(31),
                       size_t(32), size_t(33), size_t(127)}) {
        std::u16string x = base, y = base;
        x[pos] = u'a';
        y[pos] = u'B';
        CHECK(compareStringsCaseInsensitive(x, y) < 0);
        CHECK(compareStringsCaseInsensitive(y, x) > 0);
    }
    // ASCII fold compatible な非 ASCII 混在でも、上位ビット列を畳まない。
    std::u16string mixedA = base + u"東京HELLO" + base;
    std::u16string mixedB = base + u"東京hello" + base;
    CHECK_EQ(compareStringsCaseInsensitive(SStr::create(mixedA),
                                           SStr::create(mixedB)), 0);
    std::u16string highA = base + char16_t(0x8000) + u"A";
    std::u16string highB = base + char16_t(0x8000) + u"a";
    CHECK_EQ(compareStringsCaseInsensitive(SStr::create(highA),
                                           SStr::create(highB)), 0);
    std::u16string hay = base + u"needle-X" + base;
    CHECK(sstrContains(hay, std::u16string_view(u"x")));
    CHECK(!sstrContains(hay, std::u16string_view(u"q")));
}

static void test_gc() {
    // GC: ルート登録なしでは全て回収される
    size_t before = Gc::get().objectCount();
    {
        auto* s1 = SStr::create(u"temp_string");
        auto* s2 = SStr::create(u"another");
        (void)s1; (void)s2;
    }
    Gc::get().collect();
    // ルートがないため新規 2 つは回収済み
    CHECK(Gc::get().objectCount() <= before + 0);
}

extern int test_e2e_main();
extern int test_pen();
extern int test_aot_main();
extern int test_wasm_emit_main();
extern int test_wasm_compile_main();
extern int test_minify_main();
extern int test_deps_main();
extern int test_analysis_main();
extern int test_complexity_main();
extern int test_parfor_main();
extern int test_matpow_main();
extern int test_dp_main();
extern int test_pen_hoist_main();
extern int test_rewrite_main();
extern int test_optimize_main();
extern int test_parallel_strings_main();
#ifndef XYO_JIT_BACKEND_NATIVE
extern int test_scheduler_main();
#endif
extern int test_equality_literal_main();
extern int test_color_fast_main();
extern int test_motion_numeric_main();
extern int test_slot_hoist_main();
extern int test_list_codegen_bounds_main();
extern int test_nan_codegen_main();
extern int test_literal_context_main();
extern int test_numeric_promotion_main();
extern int test_type_profile_main();
extern int test_list_read_memo_main();
extern int test_danger_main();
extern int test_list_string_intern_main();
extern int test_gl_chunk_plan_main();
extern int test_scratch_compat_main();
extern int test_list_limit_main();
extern int test_layq_main();
extern int test_sstr_cons_main();
extern int test_gc_pool_main();
extern int test_opt_flags_main();
#ifndef XYO_JIT_BACKEND_NATIVE
extern int test_mlir_main();
#endif
extern int test_saikyo_main();
extern int test_saikyo_interp_main();
extern int test_x86_emit_main();
extern int test_lower_native_main();
extern int test_gpu_cpu_simd_main();
int main() {
    // A small isolated executable-mode check for the opt-in LLVM coroutine.
    // Most other tests explicitly require the legacy Fiber JIT; those tests
    // must still be run with their normal default configuration.
    if (const char* only = std::getenv("XYO_TEST_ONLY_STACKLESS_CORO");
        only && only[0] == '1')
#ifdef XYO_JIT_BACKEND_NATIVE
        return 0;
#else
        return test_scheduler_main();
#endif
    test_toNumber();
    test_digit_string_cache();
#if defined(XYO_JIT)
    test_jit_toNumber();
#endif
    test_toBoolean();
    test_toString();
    test_common_string_cache();
    test_compare();
    test_isInt();
    test_composite_string_scans();
    test_toListIndex();
    test_rt_math();
    test_rt_compare();
    test_rt_string();
    test_rt_list();
    test_rt_list_search_simd();
    test_rgb();
    test_case_insensitive();
    test_gc();
    std::printf("%d checks, %d failures\n", g_checks, g_fail);
#ifdef XYO_JIT_BACKEND_NATIVE
    int e2eFail = 0;  // native 構成ではスキップ: LLVM JIT の isCompiled/legacy codegen 前提の検査を含む
#else
    int e2eFail = test_e2e_main();
#endif
    int penFail = test_pen();
#ifdef XYO_JIT_BACKEND_NATIVE
    int aotFail = 0;  // native 構成ではスキップ: AOT は LLVM バックエンド専用
#else
    int aotFail = test_aot_main();
#endif
    int wasmEmitFail = test_wasm_emit_main();
    int wasmCompileFail = test_wasm_compile_main();
    int minifyFail = test_minify_main();
    int depsFail = test_deps_main();
    int analysisFail = test_analysis_main();
    int complexityFail = test_complexity_main();
#ifdef XYO_JIT_BACKEND_NATIVE
    int parforFail = 0;  // native 構成ではスキップ: parfor は LLVM codegen 専用の特殊化
#else
    int parforFail = test_parfor_main();
#endif
#ifdef XYO_JIT_BACKEND_NATIVE
    int matpowFail = 0;  // native 構成ではスキップ: matpow は LLVM lowering 専用
#else
    int matpowFail = test_matpow_main();
#endif
    int dpFail = test_dp_main();
#ifdef XYO_JIT_BACKEND_NATIVE
    int penHoistFail = 0;  // native 構成ではスキップ: pen hoist は LLVM codegen 専用の特殊化
#else
    int penHoistFail = test_pen_hoist_main();
#endif
    int rewriteFail = test_rewrite_main();
    int optimizeFail = test_optimize_main();
    int parallelStringsFail = test_parallel_strings_main();
#ifdef XYO_JIT_BACKEND_NATIVE
    int schedulerFail = 0;  // LLVM 専用テストは native 構成では除外
#else
    int schedulerFail = test_scheduler_main();
#endif
    int equalityLiteralFail = test_equality_literal_main();
    int colorFastFail = test_color_fast_main();
    int motionNumericFail = test_motion_numeric_main();
#ifdef XYO_JIT_BACKEND_NATIVE
    int slotHoistFail = 0;  // native 構成ではスキップ: AOT compile 含む
#else
    int slotHoistFail = test_slot_hoist_main();
#endif
#ifdef XYO_JIT_BACKEND_NATIVE
    int listCodegenBoundsFail = 0;  // native 構成ではスキップ: LLVM JIT の isCompiled/インライン化検査
#else
    int listCodegenBoundsFail = test_list_codegen_bounds_main();
#endif
#ifdef XYO_JIT_BACKEND_NATIVE
    int nanCodegenFail = 0;  // native 構成ではスキップ: AOT compile 含む（LLVM バックエンド専用）
#else
    int nanCodegenFail = test_nan_codegen_main();
#endif
#ifdef XYO_JIT_BACKEND_NATIVE
    int literalContextFail = 0;  // native 構成ではスキップ: AOT compile 含む
#else
    int literalContextFail = test_literal_context_main();
#endif
#ifdef XYO_JIT_BACKEND_NATIVE
    int numericPromotionFail = 0;  // native 構成ではスキップ: LLVM JIT の isCompiled/SSA 状態を検査
#else
    int numericPromotionFail = test_numeric_promotion_main();
#endif
    int typeProfileFail = test_type_profile_main();
    int listReadMemoFail = test_list_read_memo_main();
#ifdef XYO_JIT_BACKEND_NATIVE
    int dangerFail = 0;  // native 構成ではスキップ: LLVM 生成コードの transient append 公開を検査
#else
    int dangerFail = test_danger_main();
#endif
    int listStringInternFail = test_list_string_intern_main();
    int glChunkPlanFail = test_gl_chunk_plan_main();
    int scratchCompatFail = test_scratch_compat_main();
    int listLimitFail = test_list_limit_main();
    int layqFail = test_layq_main();
    int sstrConsFail = test_sstr_cons_main();
    int gcPoolFail = test_gc_pool_main();
    int optFlagsFail = test_opt_flags_main();
#ifdef XYO_JIT_BACKEND_NATIVE
    int mlirFail = 0;
#else
    int mlirFail = test_mlir_main();
#endif
    int saikyoFail = test_saikyo_main();
    int saikyoInterpFail = test_saikyo_interp_main();
    int x86EmitFail = test_x86_emit_main();
    int lowerNativeFail = test_lower_native_main();
    int gpuCpuSimdFail = test_gpu_cpu_simd_main();
    return (g_fail + e2eFail + penFail + aotFail + wasmEmitFail +
            wasmCompileFail + minifyFail + depsFail + analysisFail + complexityFail + parforFail + penHoistFail + rewriteFail +
            parallelStringsFail + schedulerFail + matpowFail + dpFail +
            equalityLiteralFail + colorFastFail + motionNumericFail + slotHoistFail +
            listCodegenBoundsFail + nanCodegenFail + literalContextFail + numericPromotionFail + typeProfileFail + dangerFail + listStringInternFail +
            glChunkPlanFail + scratchCompatFail + listLimitFail + listReadMemoFail + sstrConsFail + gcPoolFail +
            optFlagsFail + layqFail + mlirFail + saikyoFail + saikyoInterpFail + x86EmitFail + lowerNativeFail + optimizeFail + gpuCpuSimdFail)
               ? 1
               : 0;
}
