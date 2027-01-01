-- The strings and the expected patterns are from the tests of the `collapse_nums` pipe of VictoriaLogs 1.57:
-- https://github.com/VictoriaMetrics/VictoriaLogs/blob/v1.57.0/lib/logstorage/pipe_collapse_nums_test.go

SELECT '-- collapseNumbers';
SELECT s, collapseNumbers(s) FROM VALUES('s String',
    '',
    'foo',
    'ad',
    'abc',
    'deadbeef',
    'a b c d e f ad be:eac,dead beef ab',
    'ыва',
    '0',
    '1234567890',
    '1foo',
    '1 foo',
    'a1foo2bar34',
    'a.1Zfoo.2Tbar:34',
    'ЫВА123bar45.78',
    'ЫВА.123.bar.45.78',
    '1.23.45.67',
    '2024-12-25T10:20:30Z foo',
    '2024-12-25T10:20:30.123324+05:00 foo',
    'release v1.2.3',
    '2004-10-12T43:23:12Z abc:345',
    '123.43s',
    '123ms 2us 3h5m6s43ms43μs324ns',
    '0x1234 0XFEAD12',
    'foo123_456_789',
    'temp_23_175863242537_93_98_ abc 123 test',
    'ЙЦ123ук');

SELECT '-- collapseNumbersPretty';
SELECT s, collapseNumbersPretty(s) FROM VALUES('s String',
    '',
    'foo',
    '35.191.193.225:51648 - 2edfed59-3e98-4073-bbb2-28d321ca71a7 - - [2024/12/08 15:21:02] 10.71.20.32 GET /foo 200',
    'E1208 15:21:02.748877 62 metric_reporter.go:182',
    '2024-12-08T15:22:32.342Z error exporterhelper/queued_retry.go:101',
    '2024-12-08 15:22:32Z error exporterhelper/queued_retry.go:101',
    '2024-12-08 15:22:32,123 error exporterhelper/queued_retry.go:101',
    '2024-12-08 15:22:32.123+10:30 error exporterhelper/queued_retry.go:101',
    '2024-12-08 15:22:32.123-10:30 error exporterhelper/queued_retry.go:101',
    '2024/12/08T15:22:32-10:30 error exporterhelper/queued_retry.go:101');

SELECT '-- Units, words and names, as described in the documentation';
SELECT s, collapseNumbers(s) FROM VALUES('s String',
    '10GB 10 GB 1.5MiB 10TB 100B 10B a1b2 35ms',
    'dead db01 db1 sha256 utf8',
    '1234567 a1b2c3d a1b2c3d4');

SELECT '-- Placeholders in the argument, a zero byte and invalid UTF-8';
SELECT collapseNumbersPretty('<N>.<N>.<N>.<N> <DATE> <TIME>'), collapseNumbersPretty(collapseNumbers('10.71.20.32 2024-12-25 10:20:30'));
SELECT hex(collapseNumbers(unhex('310032FF33')));

SELECT '-- Group messages by pattern';
SELECT collapseNumbersPretty(message) AS pattern, count() AS messages
FROM VALUES('message String',
    '10.71.20.32 GET /foo 200 took 35ms',
    '10.71.20.99 GET /foo 200 took 7ms',
    'Connection 3 is closed')
GROUP BY pattern
ORDER BY messages DESC;

SELECT '-- Types of the argument';
SELECT collapseNumbers(toNullable('a 1')), collapseNumbers(NULL);
SELECT collapseNumbers(toLowCardinality('a 1')) AS res, toTypeName(res);
SELECT collapseNumbers(toFixedString('a 1', 3)); -- { serverError ILLEGAL_COLUMN }
SELECT collapseNumbersPretty(toFixedString('a 1', 3)); -- { serverError ILLEGAL_COLUMN }
SELECT collapseNumbers(1); -- { serverError ILLEGAL_TYPE_OF_ARGUMENT }

SELECT '-- The result is longer than the argument, in many rows';
SELECT
    count(),
    countIf(collapseNumbers(s) != arrayStringConcat(arrayMap(x -> '<N>', range(number % 100)), ' ')),
    countIf(collapseNumbersPretty(replaceAll(s, ' ', '-')) != arrayStringConcat(arrayMap(x -> '<UUID>', range(intDiv(number % 100, 5))), '-'))
FROM
(
    SELECT number, arrayStringConcat(arrayMap(x -> toString(x % 10), range(number % 100)), ' ') AS s
    FROM numbers(10000)
    WHERE number % 5 = 0
);
