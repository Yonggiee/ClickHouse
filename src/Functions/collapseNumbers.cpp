#include <Columns/ColumnString.h>
#include <Functions/FunctionFactory.h>
#include <Functions/FunctionStringToString.h>
#include <base/defines.h>
#include <base/types.h>

#include <array>
#include <cstring>
#include <string_view>


namespace DB
{
namespace ErrorCodes
{
    extern const int ILLEGAL_COLUMN;
}

namespace
{

/// The rules below are the ones of the `collapse_nums` pipe of VictoriaLogs 1.57, so that both produce the same patterns.
/// Adapted from https://github.com/VictoriaMetrics/VictoriaLogs/blob/v1.57.0/lib/logstorage/pipe_collapse_nums.go
/// Copyright 2019-2026 VictoriaMetrics, Inc., Apache License 2.0.

/// Classes of characters, as bit masks.
constexpr UInt8 DIGIT = 1 << 0;
constexpr UInt8 HEX_LETTER = 1 << 1;
constexpr UInt8 HEX_DIGIT = DIGIT | HEX_LETTER;
/// A number does not start in the middle of a word, except after some characters: `v1`, `0x1234`, `10T20`, `3h5m6s7`, `id_8`.
constexpr UInt8 CAN_PRECEDE_NUMBER = 1 << 2;
/// A number does not end in the middle of a word, except before some characters: `1s`, `2ms`, `3us`, `4ns`, `5h`, `6T`, `7Z`, `8_`.
constexpr UInt8 CAN_FOLLOW_NUMBER = 1 << 3;

constexpr std::array<UInt8, 256> CHAR_CLASSES = []
{
    std::array<UInt8, 256> res{};
    res.fill(CAN_PRECEDE_NUMBER | CAN_FOLLOW_NUMBER);

    for (char c : std::string_view("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_"))
        res[static_cast<UInt8>(c)] = 0;
    for (char c : std::string_view("0123456789"))
        res[static_cast<UInt8>(c)] |= DIGIT;
    for (char c : std::string_view("abcdefABCDEF"))
        res[static_cast<UInt8>(c)] |= HEX_LETTER;
    for (char c : std::string_view("_TXxvshm"))
        res[static_cast<UInt8>(c)] |= CAN_PRECEDE_NUMBER;
    for (char c : std::string_view("_TZsmhun"))
        res[static_cast<UInt8>(c)] |= CAN_FOLLOW_NUMBER;

    return res;
}();

UInt8 classOf(char c)
{
    return CHAR_CLASSES[static_cast<UInt8>(c)];
}

char * append(char * out, std::string_view s)
{
    memcpy(out, s.data(), s.size());
    return out + s.size();
}

/// Replaces numbers with `<N>`, writes the result to `out` and returns its end.
/// There is at least one character between two numbers, so a string of `size` characters has at most `(size + 1) / 2` numbers.
/// Each of them grows by at most two characters, so the result has at most `size * 2 + 1` characters.
char * collapseNumbers(const char * begin, const char * end, char * out)
{
    const char * not_copied = begin;
    const char * pos = begin;

    while (pos < end)
    {
        if (!(classOf(*pos) & HEX_DIGIT) || (pos > begin && !(classOf(pos[-1]) & CAN_PRECEDE_NUMBER)))
        {
            ++pos;
            continue;
        }

        const char * number = pos;
        UInt8 classes = 0;
        for (; pos < end && (classOf(*pos) & HEX_DIGIT); ++pos)
            classes |= classOf(*pos);

        if (pos < end && !(classOf(*pos) & CAN_FOLLOW_NUMBER))
            continue;

        /// Hexadecimal numbers usually have an even number of digits, at least four. This keeps words such as `be`, `add` and `faded`.
        const size_t size = pos - number;
        if ((classes & HEX_LETTER) && (size < 4 || size % 2 != 0))
            continue;

        out = append(out, {not_copied, number});
        out = append(out, "<N>");
        not_copied = pos;
    }

    return append(out, {not_copied, end});
}

/// Replaces `from` with `to`, which must not be longer, in place. Returns the new end of the data.
/// Occurrences are found by the character of `from` at the position `anchor`. The rarer it is, the faster is the search.
/// `get_tail_size` receives the data after an occurrence and returns how many characters of it to remove as well.
template <typename GetTailSize>
char * replaceInPlace(
    char * begin, char * end, std::string_view from, std::string_view to, size_t anchor, GetTailSize && get_tail_size)
{
    chassert(to.size() <= from.size());

    const std::string_view data(begin, end);
    size_t not_copied = 0;
    char * out = begin;

    auto copy_until = [&](size_t position)
    {
        const size_t size = position - not_copied;
        /// Nothing moves before the first replacement.
        if (out != begin + not_copied)
            memmove(out, begin + not_copied, size);
        out += size;
    };

    size_t found = data.find(from[anchor], anchor);
    while (found != std::string_view::npos)
    {
        const size_t position = found - anchor;
        if (!data.substr(position).starts_with(from))
        {
            found = data.find(from[anchor], found + 1);
            continue;
        }

        copy_until(position);
        out = append(out, to);
        not_copied = position + from.size();
        not_copied += get_tail_size(data.substr(not_copied));
        found = data.find(from[anchor], not_copied + anchor);
    }

    copy_until(data.size());
    return out;
}

/// Replaces sequences of `<N>` that look like well-known values, in place. Returns the new end of the data.
/// The order matters: a UUID contains what looks like a date, and a date with time consists of the results of the previous steps.
char * prettifyCollapsedNumbers(char * begin, char * end)
{
    auto no_tail = [](std::string_view) -> size_t { return 0; };

    auto fractional_seconds = [](std::string_view rest) -> size_t
    {
        return rest.starts_with(".<N>") || rest.starts_with(",<N>") ? strlen(".<N>") : 0;
    };

    auto time_zone = [](std::string_view rest) -> size_t
    {
        if (rest.starts_with('Z'))
            return 1;
        return rest.starts_with("+<N>:<N>") || rest.starts_with("-<N>:<N>") ? strlen("+<N>:<N>") : 0;
    };

    /// Every number has `<`, but the separators between numbers are different. In a date with time the rarest character is `D`.
    constexpr size_t separator = std::string_view("<N>").size();
    constexpr size_t letter = std::string_view("<").size();

    end = replaceInPlace(begin, end, "<N>-<N>-<N>-<N>-<N>", "<UUID>", separator, no_tail);
    end = replaceInPlace(begin, end, "<N>.<N>.<N>.<N>", "<IP4>", separator, no_tail);
    end = replaceInPlace(begin, end, "<N>:<N>:<N>", "<TIME>", separator, fractional_seconds);
    end = replaceInPlace(begin, end, "<N>-<N>-<N>", "<DATE>", separator, no_tail);
    end = replaceInPlace(begin, end, "<N>/<N>/<N>", "<DATE>", separator, no_tail);
    end = replaceInPlace(begin, end, "<DATE>T<TIME>", "<DATETIME>", letter, time_zone);
    end = replaceInPlace(begin, end, "<DATE> <TIME>", "<DATETIME>", letter, time_zone);
    return end;
}

template <bool prettify>
struct CollapseNumbersImpl
{
    static constexpr auto name = prettify ? "collapseNumbersPretty" : "collapseNumbers";

    static void vector(
        ColumnString::CharsView data,
        ColumnString::OffsetsView offsets,
        ColumnString::Chars & res_data,
        ColumnString::Offsets & res_offsets,
        size_t input_rows_count)
    {
        /// The upper bound of the size of the result, see `collapseNumbers`.
        res_data.resize_exact(data.size() * 2 + input_rows_count);
        res_offsets.resize_exact(input_rows_count);

        const char * src = reinterpret_cast<const char *>(data.data());
        char * const res_begin = reinterpret_cast<char *>(res_data.data());
        char * res = res_begin;

        ColumnString::Offset prev_offset = 0;
        for (size_t i = 0; i < input_rows_count; ++i)
        {
            char * res_end = collapseNumbers(src + prev_offset, src + offsets[i], res);
            if constexpr (prettify)
                res_end = prettifyCollapsedNumbers(res, res_end);

            res = res_end;
            res_offsets[i] = res - res_begin;
            prev_offset = offsets[i];
        }

        res_data.resize(res - res_begin);
    }

    [[noreturn]] static void vectorFixed(ColumnString::CharsView, size_t, ColumnString::Chars &, size_t)
    {
        throw Exception(ErrorCodes::ILLEGAL_COLUMN, "Cannot apply function {} to a FixedString argument", name);
    }
};

using CollapseNumbers = CollapseNumbersImpl<false>;
using CollapseNumbersPretty = CollapseNumbersImpl<true>;

}

REGISTER_FUNCTION(CollapseNumbers)
{
    FunctionDocumentation::Arguments arguments = {
        {"s", "Input string.", {"String"}}
    };
    FunctionDocumentation::IntroducedIn introduced_in = {27, 1};
    FunctionDocumentation::Category category = FunctionDocumentation::Category::StringReplacement;

    FunctionDocumentation::Description description = R"(
Replaces decimal and hexadecimal numbers in a string with the `<N>` placeholder.

Log messages that differ only in numbers, such as durations, counts, addresses, timestamps and identifiers, usually become the same string.
Group by it to find the most frequent kinds of messages.

Whether a number is replaced depends on the characters next to it:

- After an ASCII letter, it is replaced only if the letter is one of `T`, `X`, `h`, `m`, `s`, `v`, `x`. So `v1.2` becomes `v<N>.<N>` and `0x1234` becomes `0x<N>`, but `utf8` does not change.
- Before an ASCII letter, it is replaced only if the letter is one of `T`, `Z`, `h`, `m`, `n`, `s`, `u`. So `35ms` becomes `<N>ms` and `10TB` becomes `<N>TB`, but `10GB` does not change.

The letters from `a` to `f`, in any case, are hexadecimal digits.
A number with such letters is replaced only if it has an even number of digits, at least four: `a1b2` and `100B` become `<N>`, but `10B` does not change.
Words and names that look the same are replaced too: `dead` and `db01` become `<N>`, and `sha256` becomes `sh<N>`.

The result is the same as that of the [`collapse_nums`](https://docs.victoriametrics.com/victorialogs/logsql/#collapse_nums-pipe) pipe in VictoriaLogs 1.57.
    )";
    FunctionDocumentation::Syntax syntax = "collapseNumbers(s)";
    FunctionDocumentation::ReturnedValue returned_value = {"Returns the string with numbers replaced with `<N>`.", {"String"}};
    FunctionDocumentation::Examples examples = {
    {
        "Usage example",
        R"(
SELECT collapseNumbers('10.71.20.32 GET /foo 200 took 35ms') AS pattern
        )",
        R"(
┌─pattern─────────────────────────────────┐
│ <N>.<N>.<N>.<N> GET /foo <N> took <N>ms │
└─────────────────────────────────────────┘
        )"
    },
    {
        "The most frequent kinds of messages",
        R"(
SELECT collapseNumbers(message) AS pattern, count() AS messages
FROM VALUES('message String', 'Read 100 rows in 5ms', 'Read 7 rows in 12ms', 'Connection 3 is closed')
GROUP BY pattern
ORDER BY messages DESC
        )",
        R"(
┌─pattern──────────────────┬─messages─┐
│ Read <N> rows in <N>ms   │        2 │
│ Connection <N> is closed │        1 │
└──────────────────────────┴──────────┘
        )"
    }
    };
    FunctionDocumentation documentation = {description, syntax, arguments, {}, returned_value, examples, introduced_in, category};

    FunctionDocumentation::Description description_pretty = R"(
Replaces numbers in a string with placeholders the same way as [`collapseNumbers`](#collapseNumbers),
then replaces sequences of placeholders that look like well-known values:

- `<UUID>` is five numbers separated by `-`.
- `<IP4>` is four numbers separated by `.`.
- `<TIME>` is three numbers separated by `:`, with optional fractional seconds.
- `<DATE>` is three numbers separated by `-` or `/`.
- `<DATETIME>` is a date and a time separated by `T` or a space, with an optional time zone.

Only the shape of a value is checked, so the version `1.2.3.4` becomes `<IP4>`.
`<N>` that is already in the string counts as a number, so the function can also be applied to the result of `collapseNumbers`.

The result is the same as that of the [`collapse_nums prettify`](https://docs.victoriametrics.com/victorialogs/logsql/#collapse_nums-pipe) pipe in VictoriaLogs 1.57.
    )";
    FunctionDocumentation::Syntax syntax_pretty = "collapseNumbersPretty(s)";
    FunctionDocumentation::ReturnedValue returned_value_pretty = {"Returns the string with numbers and well-known values replaced with placeholders.", {"String"}};
    FunctionDocumentation::Examples examples_pretty = {
    {
        "Usage example",
        R"(
SELECT collapseNumbersPretty('2edfed59-3e98-4073-bbb2-28d321ca71a7 - [2024/12/08 15:21:02] 10.71.20.32 GET /foo 200') AS pattern
        )",
        R"(
┌─pattern──────────────────────────────────┐
│ <UUID> - [<DATETIME>] <IP4> GET /foo <N> │
└──────────────────────────────────────────┘
        )"
    }
    };
    FunctionDocumentation documentation_pretty = {description_pretty, syntax_pretty, arguments, {}, returned_value_pretty, examples_pretty, introduced_in, category};

    factory.registerFunction<FunctionStringToString<CollapseNumbers, CollapseNumbers>>(documentation);
    factory.registerFunction<FunctionStringToString<CollapseNumbersPretty, CollapseNumbersPretty>>(documentation_pretty);
}

}
