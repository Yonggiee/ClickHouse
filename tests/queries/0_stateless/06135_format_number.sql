SELECT 'Groups of three digits';
SELECT formatNumber(n), formatNumber(-n), formatNumber(n, 0), formatNumber(n, 2)
FROM (SELECT arrayJoin([0, 1, 12, 123, 1234, 12345, 123456, 1234567, 12345678, 123456789, 1234567890]) AS n);

SELECT 'Limits of the integer types';
SELECT formatNumber(-128::Int8), formatNumber(255::UInt8), formatNumber(-9223372036854775808), formatNumber(18446744073709551615);
SELECT formatNumber(toInt256('-57896044618658097711785492504343953926634992332820282019728792003956564819968'));

SELECT 'Floating point numbers';
SELECT formatNumber(1234567.891), formatNumber(1234567.891, 0), formatNumber(1234567.891, 2), formatNumber(1234567.891, 5), formatNumber(-1234567.891::Float32, 1);
SELECT formatNumber(0.5), formatNumber(0.5, 0), formatNumber(999.5, 0), formatNumber(-999999.5, 0), formatNumber(-0.001, 2);
SELECT formatNumber(nan), formatNumber(inf), formatNumber(-inf), formatNumber(nan, 2), formatNumber(inf, 2), formatNumber(-inf, 2);
SELECT formatNumber(toBFloat16(4096)), formatNumber(toBFloat16(4096), 2), toDecimalString(toBFloat16(-0.5), 3);

SELECT 'Only the integer part is separated, also in numbers with an exponent';
SELECT formatNumber(0.123456789), formatNumber(1234.123456789), formatNumber(1e20), formatNumber(1e22), formatNumber(-1.2345e-7), formatNumber(1e22, 1);

SELECT 'Decimals';
SELECT formatNumber(toDecimal32('1234.50', 2)), formatNumber(toDecimal32('1234.50', 2), 2), formatNumber(toDecimal32('1234.50', 2), 4);
SELECT formatNumber(toDecimal64('999999.995', 3), 2), formatNumber(toDecimal64('-999999.995', 3), 2), formatNumber(toDecimal64('999999.994', 3), 2);
SELECT formatNumber(toDecimal256('123456789012345678901234567890.123456789', 9)), formatNumber(toDecimal256('-123456789012345678901234567890.123456789', 9), 3);

SELECT 'Separators';
SELECT formatNumber(n, 2, '.', ','), formatNumber(n, 2, ' ', ','), formatNumber(n, 2, '\''), formatNumber(n, 0, ' ')
FROM (SELECT arrayJoin([1234567.891, -12.3, 0]) AS n);
SELECT formatNumber(1234567.891, 2, '’'), formatNumber(1234567.891, 2, '', ','), formatNumber(1234567.891, 2, ',', ''), formatNumber(1234567.891, 2, ' thousand ', ' point ');
SELECT formatNumber(nan, 2, '.', ','), formatNumber(-inf, 2, '.', ',');

SELECT 'Kinds of columns';
SELECT formatNumber(NULL), formatNumber(1234, NULL), toTypeName(formatNumber(1234)), toTypeName(formatNumber(1234::Nullable(Int32), 2));
SELECT formatNumber(if(number = 1, NULL, number * 1000)), formatNumber((number * 1000)::LowCardinality(UInt64), 1), formatNumber((number * 1000)::Dynamic, 2), formatNumber(materialize(1000)), formatNumber(1000)
FROM numbers(3) SETTINGS allow_suspicious_low_cardinality_types = 1;
SELECT formatNumber(number) FROM numbers(0);

SELECT '`Bool` is a number, regardless of the settings for its text';
SELECT formatNumber(true), formatNumber(false, 1), formatNumber(materialize(true)) SETTINGS bool_true_representation = 'yes';

SELECT 'Numbers that are too large for `decimals` do not matter if they are not in the result';
SELECT formatNumber(if(x < 1e60, x, NULL), 2) FROM (SELECT arrayJoin([1234.5, 1e60]) AS x);
SELECT formatNumber(x, 2) FROM (SELECT toLowCardinality(if(number % 2, 1e60, 1000.)) AS x FROM numbers(4)) WHERE x < 1e60
SETTINGS allow_suspicious_low_cardinality_types = 1;

SELECT 'Without the separators, the result is the same as that of `toString` and `toDecimalString`';
SELECT
    count(),
    countIf(match(formatNumber(i), '^-?[0-9]{1,3}(,[0-9]{3})*$')),
    countIf(match(formatNumber(d), '^-?[0-9]{1,3}(,[0-9]{3})*([.][0-9]+)?$')),
    countIf(match(formatNumber(f, 3), '^-?[0-9]{1,3}(,[0-9]{3})*[.][0-9]{3}$')),
    countIf(replaceAll(formatNumber(i), ',', '') = toString(i)),
    countIf(replaceAll(formatNumber(d), ',', '') = toString(d)),
    countIf(replaceAll(formatNumber(d, 4), ',', '') = toDecimalString(d, 4)),
    countIf(replaceAll(formatNumber(f, 3), ',', '') = toDecimalString(f, 3))
FROM
(
    SELECT
        -- Different numbers of digits.
        bitShiftRight(reinterpretAsInt64(sipHash64(number)), number % 64) AS i,
        toDecimal128(i, 9) / 1000000 AS d,
        i / 1000 AS f
    FROM numbers(10000)
);

SELECT 'Errors';
SELECT formatNumber(); -- { serverError NUMBER_OF_ARGUMENTS_DOESNT_MATCH }
SELECT formatNumber(1234, 2, ',', '.', 1); -- { serverError NUMBER_OF_ARGUMENTS_DOESNT_MATCH }
SELECT formatNumber('1234'); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT formatNumber(1234, -1); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT formatNumber(1234, ','); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT formatNumber(NULL::Nullable(Int32), ','); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT formatNumber(1234, materialize(2)); -- { serverError ILLEGAL_COLUMN }
SELECT formatNumber(1234, 2, 3); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }
SELECT formatNumber(1234, 2, materialize(',')); -- { serverError ILLEGAL_COLUMN }
SELECT formatNumber(1234, 2, ',', materialize('.')); -- { serverError ILLEGAL_COLUMN }
SELECT formatNumber(1234, 78); -- { serverError CANNOT_PRINT_FLOAT_OR_DOUBLE_NUMBER }
SELECT formatNumber(1234.5, 61); -- { serverError CANNOT_PRINT_FLOAT_OR_DOUBLE_NUMBER }
SELECT formatNumber(1e60, 2); -- { serverError CANNOT_PRINT_FLOAT_OR_DOUBLE_NUMBER }
