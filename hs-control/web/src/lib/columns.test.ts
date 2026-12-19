import { describe, expect, it } from 'vitest';
import { checkValue, describe as describeColumn, intRange, isLongText } from './columns';
import { col } from './testing';

// The same cases as tests/content_changes_test.h (IntegerRangeTest, DecimalAndFloatTest, TextEnumDateTest): the
// form's check must agree with the server's CheckValue.
describe('columns.ts', () => {
	it('checks integer ranges by width and sign', () => {
		const tiny = col('a', 'tinyint(4)');
		const utiny = col('b', 'tinyint(3) unsigned');
		const big = col('c', 'bigint(20) unsigned');
		expect(intRange(tiny)).toEqual([-128n, 127n]);
		expect(checkValue(tiny, '127')).toBe('');
		expect(checkValue(tiny, '-128')).toBe('');
		expect(checkValue(tiny, '128')).toBe('128 is above 127');
		expect(checkValue(tiny, '-129')).toBe('-129 is below -128');
		expect(checkValue(utiny, '255')).toBe('');
		expect(checkValue(utiny, '-1')).toBe('-1 is below 0');
		expect(checkValue(utiny, '-0')).toBe('');
		expect(checkValue(utiny, '007')).toBe('');
		expect(checkValue(big, '18446744073709551615')).toBe('');
		expect(checkValue(big, '18446744073709551616')).toBe('18446744073709551616 is above 18446744073709551615');
		expect(checkValue(tiny, '1.5')).toBe("'1.5' is not a whole number");
		expect(checkValue(tiny, '')).toBe("'' is not a whole number");
		expect(checkValue(tiny, '+1')).toBe("'+1' is not a whole number");
	});

	it('checks NULL against the column', () => {
		expect(checkValue(col('a', 'int(11)'), null)).toBe('must not be NULL');
		expect(checkValue(col('a', 'int(11)', { nullable: true }), null)).toBe('');
	});

	it('checks decimals and floats', () => {
		const dec = col('d', 'decimal(5,2)', { precision: 5, scale: 2 });
		expect(checkValue(dec, '123.45')).toBe('');
		expect(checkValue(dec, '-0.5')).toBe('');
		expect(checkValue(dec, '1234.5')).toBe('1234.5 has more than 3 digits before the point');
		expect(checkValue(dec, '1.234')).toBe('1.234 has more than 2 digits after the point');
		expect(checkValue(col('d2', 'decimal(6,3)'), '123.456')).toBe(''); // shape from the type text
		expect(checkValue(dec, 'abc')).toBe("'abc' is not a decimal number");
		const f = col('f', 'float');
		expect(checkValue(f, '1.25')).toBe('');
		expect(checkValue(f, '-3e5')).toBe('');
		expect(checkValue(f, ' 1')).toBe("' 1' is not a number");
		expect(checkValue(f, 'nan')).toBe("'nan' is not a number");
		expect(checkValue(f, '1e39')).toBe("1e39 is out of a FLOAT's range");
		expect(checkValue(col('g', 'double'), '1e39')).toBe('');
	});

	it('checks text lengths in characters for UTF-8 varchar and in bytes for text', () => {
		const v = col('v', 'varchar(4)');
		expect(checkValue(v, 'Café')).toBe('');
		expect(checkValue(v, 'Cafés')).toBe('is 5 characters, longer than 4');
		const bytes = col('b', 'varchar(4)', { utf8: false });
		expect(checkValue(bytes, 'Café')).toBe('is 5 bytes, longer than 4');
		const t = col('t', 'tinytext', { max_length: 255, octet_length: 255 });
		expect(checkValue(t, 'x'.repeat(255))).toBe('');
		expect(checkValue(t, 'é'.repeat(128))).toBe('is 256 bytes, longer than 255');
	});

	it('checks enum, set, dates and times', () => {
		const e = col('e', "enum('a','b')", { values: ['a', 'b'] });
		expect(checkValue(e, 'a')).toBe('');
		expect(checkValue(e, 'c')).toBe("'c' is not one of 'a', 'b'");
		const s = col('s', "set('x','y')", { values: ['x', 'y'] });
		expect(checkValue(s, 'x,y')).toBe('');
		expect(checkValue(s, '')).toBe('');
		expect(checkValue(s, 'x,z')).toBe("'z' is not a member of the set");
		expect(checkValue(col('d', 'date'), '2026-12-13')).toBe('');
		expect(checkValue(col('d', 'date'), '13/12/2026')).toBe("'13/12/2026' is not a date (YYYY-MM-DD)");
		expect(checkValue(col('t', 'datetime'), '2026-12-13 10:00:00')).toBe('');
		expect(checkValue(col('t', 'datetime'), '2026-12-13 10:00')).toContain('is not a date and time');
		expect(checkValue(col('t', 'time'), '-838:59:59')).toBe('');
		expect(checkValue(col('y', 'year'), '2026')).toBe('');
	});

	it('describes columns and spots long text', () => {
		expect(describeColumn(col('a', 'tinyint(3) unsigned', { nullable: true }))).toBe('tinyint(3) unsigned, 0 to 255, NULL allowed');
		expect(describeColumn(col('n', 'varchar(64)'))).toBe('varchar(64), up to 64 characters');
		expect(isLongText(col('n', 'varchar(64)'))).toBe(false);
		expect(isLongText(col('n', 'text'))).toBe(true);
		expect(isLongText(col('n', 'varchar(1024)'))).toBe(true);
	});
});
