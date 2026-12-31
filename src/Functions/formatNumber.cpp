#include <Columns/ColumnString.h>
#include <DataTypes/DataTypeLowCardinality.h>
#include <DataTypes/DataTypeString.h>
#include <DataTypes/DataTypesNumber.h>
#include <Functions/FunctionFactory.h>
#include <Functions/IFunction.h>
#include <Common/PODArray.h>
#include <Common/StringUtils.h>
#include <Common/assert_cast.h>
#include <Common/memcpySmall.h>

#include <algorithm>
#include <string_view>


namespace DB
{

namespace
{

/// The padding allows copying short strings in chunks of 16 bytes, which is faster than `memcpy`.
using Separator = PaddedPODArray<char>;

char * append(char * out, const char * data, size_t size)
{
    memcpySmallAllowReadWriteOverflow15(out, data, size);
    return out + size;
}

/// Appends the text of a number to `chars`. Puts `group_separator` between the groups of three digits of the integer part
/// and `decimal_separator` in place of the decimal point. Everything else stays as it is: the sign, the exponent, `nan` and `inf`.
/// `number` must have a padding as well, like the strings in `ColumnString`.
void insertWithSeparators(
    ColumnString::Chars & chars, std::string_view number, const Separator & group_separator, const Separator & decimal_separator)
{
    const char * const begin = number.data();
    const char * const end = begin + number.size();

    const char * const digits_begin = begin + number.starts_with('-');
    const char * const digits_end = std::find_if_not(digits_begin, end, isNumericASCII);
    const bool has_decimal_point = digits_end != end && *digits_end == '.';
    const size_t num_digits = digits_end - digits_begin;
    const size_t num_separators = num_digits ? (num_digits - 1) / 3 : 0;

    const size_t old_size = chars.size();
    chars.resize(
        old_size + number.size() + num_separators * group_separator.size()
        + (has_decimal_point ? decimal_separator.size() : 0) - has_decimal_point);
    char * out = reinterpret_cast<char *>(chars.data() + old_size);

    /// The first group can be shorter than three digits.
    const char * pos = digits_end - num_separators * 3;
    out = append(out, begin, pos - begin);
    for (; pos != digits_end; pos += 3)
    {
        out = append(out, group_separator.data(), group_separator.size());
        out = append(out, pos, 3);
    }

    if (has_decimal_point)
    {
        out = append(out, decimal_separator.data(), decimal_separator.size());
        ++pos;
    }
    append(out, pos, end - pos);
}

class FunctionFormatNumber final : public IFunction
{
public:
    static constexpr auto name = "formatNumber";
    static FunctionPtr create(ContextPtr context) { return std::make_shared<FunctionFormatNumber>(context); }

    explicit FunctionFormatNumber(ContextPtr context)
        : to_string(FunctionFactory::instance().get("toString", context))
        , to_decimal_string(FunctionFactory::instance().get("toDecimalString", context))
    {
    }

    [[nodiscard]] String getName() const override { return name; }

    [[nodiscard]] bool isVariadic() const override { return true; }
    [[nodiscard]] size_t getNumberOfArguments() const override { return 0; }

    [[nodiscard]] bool isSuitableForShortCircuitArgumentsExecution(const DataTypesWithConstInfo & /*arguments*/) const override { return true; }

    [[nodiscard]] bool useDefaultImplementationForConstants() const override { return true; }
    [[nodiscard]] ColumnNumbers getArgumentsThatAreAlwaysConstant() const override { return {1, 2, 3}; }

    /// With `decimals`, large floating-point numbers throw. A row whose result is NULL, or an unused dictionary entry
    /// of a `LowCardinality` argument, may hold such a number.
    [[nodiscard]] bool canBeExecutedOnDefaultArguments(const ColumnsWithTypeAndName & arguments) const override
    {
        return arguments.size() == 1 || !isFloat(removeLowCardinalityAndNullable(arguments[0].type));
    }

    [[nodiscard]] String getSignatureString() const override
    {
        /// `decimals` cannot be skipped. A single signature with `[const UInt8], [const String], [const String]` would accept
        /// `formatNumber(1234, ',')`, because each optional group is optional on its own.
        return "(Number) -> String OR (Number, const UInt8, [const String], [const String]) -> String";
    }

    [[nodiscard]] DataTypePtr getReturnTypeForDefaultImplementationForDynamic() const override
    {
        return std::make_shared<DataTypeString>();
    }

    [[nodiscard]] ColumnPtr executeImpl(const ColumnsWithTypeAndName & arguments, const DataTypePtr & result_type, size_t input_rows_count) const override
    {
        /// The existing functions write and round the digits, so this function only has to add the separators.
        const bool has_decimals = arguments.size() > 1;
        ColumnsWithTypeAndName number_arguments(arguments.begin(), arguments.begin() + (has_decimals ? 2 : 1));
        /// `toString` writes a `Bool` as a word that depends on the settings. Here it is a number, like any other `UInt8`.
        if (isUInt8(number_arguments[0].type))
            number_arguments[0].type = std::make_shared<DataTypeUInt8>();
        const ColumnPtr numbers_column = (has_decimals ? to_decimal_string : to_string)
            ->build(number_arguments)
            ->execute(number_arguments, result_type, input_rows_count, /* dry_run = */ false);
        const auto & numbers = assert_cast<const ColumnString &>(*numbers_column);

        const Separator group_separator = getSeparator(arguments, 2, ",");
        const Separator decimal_separator = getSeparator(arguments, 3, ".");

        auto result = ColumnString::create();
        ColumnString::Chars & chars = result->getChars();
        ColumnString::Offsets & offsets = result->getOffsets();
        offsets.resize(input_rows_count);
        /// Enough for separators of one character, because there are at least three digits for each of them.
        chars.reserve(numbers.getChars().size() + numbers.getChars().size() / 3);

        for (size_t i = 0; i < input_rows_count; ++i)
        {
            insertWithSeparators(chars, numbers.getDataAt(i), group_separator, decimal_separator);
            offsets[i] = chars.size();
        }

        return result;
    }

private:
    static Separator getSeparator(const ColumnsWithTypeAndName & arguments, size_t index, std::string_view default_separator)
    {
        const std::string_view separator = arguments.size() > index ? arguments[index].column->getDataAt(0) : default_separator;
        return Separator(separator.data(), separator.data() + separator.size());
    }

    FunctionOverloadResolverPtr to_string;
    FunctionOverloadResolverPtr to_decimal_string;
};

}

REGISTER_FUNCTION(FormatNumber)
{
    FunctionDocumentation::Description description = R"(
Formats a number for reading: puts a separator between the groups of three digits, so `1234567.891` becomes `1,234,567.891`.

With `decimals`, the number is rounded to that many decimal places and padded with zeros, as in [`toDecimalString`](/reference/functions/regular-functions/type-conversion-functions#toDecimalString).
Without it, the number has the same digits as in [`toString`](/reference/functions/regular-functions/type-conversion-functions#toString).

Only the integer part is separated into groups.
Without `decimals`, very large and very small floating-point numbers are written with an exponent, such as `1e22`, and get no separators.
With it, a finite floating-point number whose absolute value is `1e60` or more throws an exception.
    )";
    FunctionDocumentation::Syntax syntax = "formatNumber(number[, decimals[, group_separator[, decimal_separator]]])";
    FunctionDocumentation::Arguments arguments = {
        {"number", "The number to format. A `Bool` is formatted as a `UInt8`, so `true` becomes `1`.", {"(U)Int*", "Float*", "BFloat16", "Decimal"}},
        {"decimals", "Optional. The number of decimal places: at most 60 for floating-point numbers, 154 for `Decimal512`, and 77 for the other types. By default, the number is not rounded.", {"const UInt8"}},
        {"group_separator", "Optional. The separator between the groups of digits. The default is `,`.", {"const String"}},
        {"decimal_separator", "Optional. The separator between the integer part and the decimal places. The default is `.`.", {"const String"}}
    };
    FunctionDocumentation::ReturnedValue returned_value = {"Returns the formatted number.", {"String"}};
    FunctionDocumentation::Examples examples = {
    {
        "Usage example",
        R"(
SELECT formatNumber(1234567), formatNumber(1234567.891), formatNumber(1234567.891, 2)
        )",
        R"(
┌─formatNumber(1234567)─┬─formatNumber(1234567.891)─┬─formatNumber(1234567.891, 2)─┐
│ 1,234,567             │ 1,234,567.891             │ 1,234,567.89                 │
└───────────────────────┴───────────────────────────┴──────────────────────────────┘
        )"
    },
    {
        "Separators of other countries",
        R"(
SELECT
    formatNumber(1234567.891, 2, '.', ',') AS german,
    formatNumber(1234567.891, 2, ' ', ',') AS french,
    formatNumber(1234567.891, 2, '\'') AS swiss
        )",
        R"(
┌─german───────┬─french───────┬─swiss────────┐
│ 1.234.567,89 │ 1 234 567,89 │ 1'234'567.89 │
└──────────────┴──────────────┴──────────────┘
        )"
    }
    };
    FunctionDocumentation::IntroducedIn introduced_in = {27, 1};
    FunctionDocumentation::Category category = FunctionDocumentation::Category::Other;
    FunctionDocumentation documentation = {description, syntax, arguments, {}, returned_value, examples, introduced_in, category};

    factory.registerFunction<FunctionFormatNumber>(documentation);
}

}
