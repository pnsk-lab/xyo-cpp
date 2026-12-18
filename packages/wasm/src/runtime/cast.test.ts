import { describe, expect, test } from 'bun:test'
import {
  clamp,
  compare,
  formatBubbleText,
  isInt,
  isWhiteSpace,
  keyArgToScratchKey,
  limitPrecision,
  scratchCos,
  scratchMod,
  scratchSin,
  scratchTan,
  toBoolean,
  toListIndex,
  toNumber,
  toString,
  wrapClamp,
} from './cast'

describe('toNumber', () => {
  test('numbers pass through, NaN becomes 0', () => {
    expect(toNumber(12)).toBe(12)
    expect(toNumber(-3.5)).toBe(-3.5)
    expect(toNumber(0)).toBe(0)
    expect(Object.is(toNumber(-0), -0)).toBe(true)
    expect(toNumber(NaN)).toBe(0)
    expect(toNumber(Infinity)).toBe(Infinity)
    expect(toNumber(-Infinity)).toBe(-Infinity)
  })

  test('strings use host Number conversion', () => {
    expect(toNumber('  12  ')).toBe(12)
    expect(toNumber('')).toBe(0)
    expect(toNumber('  ')).toBe(0)
    expect(toNumber('0x10')).toBe(16)
    expect(toNumber('0b101')).toBe(5)
    expect(toNumber('0o17')).toBe(15)
    expect(toNumber('Infinity')).toBe(Infinity)
    expect(toNumber('+Infinity')).toBe(Infinity)
    expect(toNumber('-Infinity')).toBe(-Infinity)
    expect(toNumber('1e999')).toBe(Infinity)
    expect(toNumber('12px')).toBe(0)
    expect(toNumber('hello')).toBe(0)
    expect(toNumber('2.5')).toBe(2.5)
  })

  test('booleans and host null/undefined', () => {
    expect(toNumber(true)).toBe(1)
    expect(toNumber(false)).toBe(0)
    expect(toNumber(null)).toBe(0)
    expect(toNumber(undefined)).toBe(0)
  })
})

describe('toBoolean', () => {
  test('booleans pass through', () => {
    expect(toBoolean(true)).toBe(true)
    expect(toBoolean(false)).toBe(false)
  })

  test('special strings are false, case-insensitive for "false" only', () => {
    expect(toBoolean('')).toBe(false)
    expect(toBoolean('0')).toBe(false)
    expect(toBoolean('false')).toBe(false)
    expect(toBoolean('FALSE')).toBe(false)
    expect(toBoolean('False')).toBe(false)
    expect(toBoolean('fAlSe')).toBe(false)
  })

  test('no trimming: near-miss strings are true', () => {
    expect(toBoolean(' ')).toBe(true)
    expect(toBoolean('00')).toBe(true)
    expect(toBoolean('False ')).toBe(true)
    expect(toBoolean(' false')).toBe(true)
    expect(toBoolean(' 0')).toBe(true)
    expect(toBoolean('true')).toBe(true)
    expect(toBoolean('hello')).toBe(true)
    expect(toBoolean('10')).toBe(true)
  })

  test('other values use host Boolean()', () => {
    expect(toBoolean(0)).toBe(false)
    expect(toBoolean(-0)).toBe(false)
    expect(toBoolean(NaN)).toBe(false)
    expect(toBoolean(1)).toBe(true)
    expect(toBoolean(-1)).toBe(true)
    expect(toBoolean(Infinity)).toBe(true)
    expect(toBoolean(null)).toBe(false)
    expect(toBoolean(undefined)).toBe(false)
  })
})

describe('toString', () => {
  test('host String() conversion', () => {
    expect(toString('hello')).toBe('hello')
    expect(toString('')).toBe('')
    expect(toString(true)).toBe('true')
    expect(toString(false)).toBe('false')
    expect(toString(42)).toBe('42')
    expect(toString(0.1 + 0.2)).toBe('0.30000000000000004')
    expect(toString(1e21)).toBe('1e+21')
    expect(toString(Infinity)).toBe('Infinity')
    expect(toString(-Infinity)).toBe('-Infinity')
    expect(toString(NaN)).toBe('NaN')
    expect(toString(-0)).toBe('0')
    expect(toString(null)).toBe('null')
    expect(toString(undefined)).toBe('undefined')
    expect(toString([1, 2, 3])).toBe('1,2,3')
  })
})

describe('isWhiteSpace', () => {
  test('null and empty/whitespace-only strings only', () => {
    expect(isWhiteSpace(null)).toBe(true)
    expect(isWhiteSpace('')).toBe(true)
    expect(isWhiteSpace('   ')).toBe(true)
    expect(isWhiteSpace('\t\n ')).toBe(true)
    expect(isWhiteSpace(' a ')).toBe(false)
    expect(isWhiteSpace('a')).toBe(false)
    expect(isWhiteSpace(0)).toBe(false)
    expect(isWhiteSpace(false)).toBe(false)
    expect(isWhiteSpace(undefined)).toBe(false)
  })
})

describe('compare', () => {
  test('numeric when both parse as numbers', () => {
    expect(compare('10', '9')).toBeGreaterThan(0)
    expect(compare('10', 2)).toBeGreaterThan(0)
    expect(compare(2, '10')).toBeLessThan(0)
    expect(compare(5, 5)).toBe(0)
    expect(compare(true, 1)).toBe(0)
    expect(compare(false, 0)).toBe(0)
    expect(compare('2.5', '2.5')).toBe(0)
    expect(compare(1, 1.5)).toBe(-0.5)
  })

  test('case-insensitive string comparison when either is NaN', () => {
    expect(compare('apple', 'Banana')).toBe(-1)
    expect(compare('Banana', 'apple')).toBe(1)
    expect(compare('ABC', 'abc')).toBe(0)
    expect(compare('hello', 5)).toBe(1)
    expect(compare(5, 'hello')).toBe(-1)
    expect(compare('hello', 'hello')).toBe(0)
  })

  test('whitespace strings are non-numeric here', () => {
    expect(compare('', 0)).toBe(-1)
    expect(compare(' ', '0')).toBe(-1)
    expect(compare('', '')).toBe(0)
    expect(compare(0, '')).toBeGreaterThan(0)
    expect(compare(null, 0)).toBe(1)
  })

  test('infinities: equal infinities compare equal', () => {
    expect(compare('Infinity', Infinity)).toBe(0)
    expect(compare(Infinity, Infinity)).toBe(0)
    expect(compare(-Infinity, -Infinity)).toBe(0)
    expect(compare(Infinity, 1e308)).toBe(Infinity)
    expect(compare(-Infinity, 0)).toBe(-Infinity)
    expect(compare('Infinity', 5)).toBe(Infinity)
  })
})

describe('isInt', () => {
  test('numbers: NaN is int, integral values are int', () => {
    expect(isInt(NaN)).toBe(true)
    expect(isInt(2)).toBe(true)
    expect(isInt(2.0)).toBe(true)
    expect(isInt(2.5)).toBe(false)
    expect(isInt(Infinity)).toBe(false)
  })

  test('booleans always int; strings int iff no dot', () => {
    expect(isInt(true)).toBe(true)
    expect(isInt(false)).toBe(true)
    expect(isInt('2')).toBe(true)
    expect(isInt('hello')).toBe(true)
    expect(isInt('2.0')).toBe(false)
    expect(isInt('.5')).toBe(false)
    expect(isInt(null)).toBe(false)
    expect(isInt(undefined)).toBe(false)
  })
})

describe('toListIndex', () => {
  test('numeric indices are 1-based and floored', () => {
    expect(toListIndex(1, 5, false)).toBe(1)
    expect(toListIndex(5, 5, false)).toBe(5)
    expect(toListIndex('2', 5, false)).toBe(2)
    expect(toListIndex(' 2 ', 5, false)).toBe(2)
    expect(toListIndex('2.9', 5, false)).toBe(2)
    expect(toListIndex(2.9, 5, false)).toBe(2)
    expect(toListIndex('1e2', 200, false)).toBe(100)
    expect(toListIndex(true, 5, false)).toBe(1)
  })

  test('out of range is INVALID', () => {
    expect(toListIndex(0, 5, false)).toBe('INVALID')
    expect(toListIndex(6, 5, false)).toBe('INVALID')
    expect(toListIndex(-1, 5, false)).toBe('INVALID')
    expect(toListIndex('-1', 5, false)).toBe('INVALID')
    expect(toListIndex('0', 5, false)).toBe('INVALID')
    expect(toListIndex(false, 5, false)).toBe('INVALID')
    expect(toListIndex(1, 0, false)).toBe('INVALID')
    expect(toListIndex(NaN, 5, false)).toBe('INVALID')
    expect(toListIndex('hello', 5, false)).toBe('INVALID')
  })

  test('"all" only when acceptAll', () => {
    expect(toListIndex('all', 5, true)).toBe('ALL')
    expect(toListIndex('all', 5, false)).toBe('INVALID')
    expect(toListIndex('all', 0, true)).toBe('ALL')
    expect(toListIndex('all', 0, false)).toBe('INVALID')
  })

  test('"last" is length when non-empty', () => {
    expect(toListIndex('last', 5, false)).toBe(5)
    expect(toListIndex('last', 0, false)).toBe('INVALID')
  })

  test('"random"/"any" land in range, INVALID when empty', () => {
    for (let i = 0; i < 50; i++) {
      const r = toListIndex('random', 4, false)
      expect(typeof r).toBe('number')
      expect(r as number).toBeGreaterThanOrEqual(1)
      expect(r as number).toBeLessThanOrEqual(4)
      const a = toListIndex('any', 4, false)
      expect(typeof a).toBe('number')
      expect(a as number).toBeGreaterThanOrEqual(1)
      expect(a as number).toBeLessThanOrEqual(4)
    }
    expect(toListIndex('random', 0, false)).toBe('INVALID')
    expect(toListIndex('any', 0, false)).toBe('INVALID')
    expect(toListIndex('random', 1, false)).toBe(1)
  })

  test('special strings are exact and case-sensitive', () => {
    expect(toListIndex('All', 5, true)).toBe('INVALID')
    expect(toListIndex('LAST', 5, false)).toBe('INVALID')
    expect(toListIndex('Random', 5, false)).toBe('INVALID')
    expect(toListIndex(' all', 5, true)).toBe('INVALID')
  })
})

describe('clamp / wrapClamp', () => {
  test('clamp bounds the value', () => {
    expect(clamp(5, 0, 10)).toBe(5)
    expect(clamp(-1, 0, 10)).toBe(0)
    expect(clamp(11, 0, 10)).toBe(10)
    expect(clamp(0, 0, 10)).toBe(0)
    expect(clamp(10, 0, 10)).toBe(10)
  })

  test('wrapClamp wraps into the inclusive range', () => {
    expect(wrapClamp(7, 1, 5)).toBe(2)
    expect(wrapClamp(0, 1, 5)).toBe(5)
    expect(wrapClamp(-11, -10, 6)).toBe(6)
    expect(wrapClamp(3, 1, 5)).toBe(3)
    expect(wrapClamp(1, 1, 5)).toBe(1)
    expect(wrapClamp(5, 1, 5)).toBe(5)
    expect(wrapClamp(6, 1, 5)).toBe(1)
    expect(wrapClamp(180, -180, 180)).toBe(180)
    expect(wrapClamp(181, -180, 180)).toBe(-180)
    expect(wrapClamp(-181, -180, 180)).toBe(180)
  })
})

describe('limitPrecision', () => {
  test('snaps near-integers within 1e-9 only', () => {
    expect(limitPrecision(3)).toBe(3)
    expect(limitPrecision(3.00000001)).toBe(3.00000001)
    expect(limitPrecision(2.99999999)).toBe(2.99999999)
    expect(limitPrecision(3.0000000004)).toBe(3)
    expect(limitPrecision(2.9999999996)).toBe(3)
    expect(limitPrecision(1.5)).toBe(1.5)
    expect(limitPrecision(-2.0000000004)).toBe(-2)
    expect(limitPrecision(0.49)).toBe(0.49)
  })
})

describe('scratchMod', () => {
  test('floored modulo', () => {
    expect(scratchMod(7, 3)).toBe(1)
    expect(scratchMod(-7, 3)).toBe(2)
    expect(scratchMod(7, -3)).toBe(-2)
    expect(scratchMod(-7, -3)).toBe(-1)
    expect(scratchMod(6, 3)).toBe(0)
    expect(scratchMod(5.5, 2)).toBe(1.5)
    expect(scratchMod(-5.5, 2)).toBe(0.5)
  })

  test('mod 0 is NaN', () => {
    expect(scratchMod(5, 0)).toBeNaN()
    expect(scratchMod(0, 0)).toBeNaN()
  })
})

describe('scratchSin / scratchCos / scratchTan', () => {
  test('sin/cos round to 10 decimal places', () => {
    expect(scratchSin(0)).toBe(0)
    expect(scratchSin(90)).toBe(1)
    expect(scratchSin(30)).toBe(0.5)
    expect(scratchSin(45)).toBe(0.7071067812)
    expect(scratchSin(-90)).toBe(-1)
    expect(scratchSin(180)).toBe(0)
    expect(scratchCos(0)).toBe(1)
    expect(scratchCos(90)).toBe(0)
    expect(scratchCos(60)).toBe(0.5)
    expect(scratchCos(45)).toBe(0.7071067812)
    expect(scratchCos(180)).toBe(-1)
  })

  test('tan handles vertical asymptotes exactly', () => {
    expect(scratchTan(0)).toBe(0)
    expect(scratchTan(45)).toBe(1)
    expect(scratchTan(30)).toBe(0.5773502692)
    expect(scratchTan(90)).toBe(Infinity)
    expect(scratchTan(270)).toBe(-Infinity)
    expect(scratchTan(-90)).toBe(-Infinity)
    expect(scratchTan(-270)).toBe(Infinity)
    expect(scratchTan(450)).toBe(Infinity)
    expect(scratchTan(180) === 0).toBe(true)
  })
})

describe('formatBubbleText', () => {
  test('non-integers with abs >= 0.01 get exactly 2 decimal places', () => {
    expect(formatBubbleText(1.234)).toBe('1.23')
    expect(formatBubbleText(1.005)).toBe('1.00')
    expect(formatBubbleText(-1.234)).toBe('-1.23')
    expect(formatBubbleText(12.5)).toBe('12.50')
  })

  test('integers, tiny numbers, and non-numbers are untouched', () => {
    expect(formatBubbleText(3)).toBe('3')
    expect(formatBubbleText(0)).toBe('0')
    expect(formatBubbleText(0.001)).toBe('0.001')
    expect(formatBubbleText(0.0099)).toBe('0.0099')
    expect(formatBubbleText(-0.001)).toBe('-0.001')
    expect(formatBubbleText('hello')).toBe('hello')
    expect(formatBubbleText('1.234')).toBe('1.234')
    expect(formatBubbleText(true)).toBe('true')
    expect(formatBubbleText('')).toBe('')
  })

  test('truncates to 330 characters', () => {
    const long = 'x'.repeat(400)
    expect(formatBubbleText(long)).toBe('x'.repeat(330))
    expect(formatBubbleText('x'.repeat(330)).length).toBe(330)
    expect(formatBubbleText('x'.repeat(331)).length).toBe(330)
  })
})

describe('keyArgToScratchKey', () => {
  test('special names pass through exactly', () => {
    expect(keyArgToScratchKey('space')).toBe('space')
    expect(keyArgToScratchKey('left arrow')).toBe('left arrow')
    expect(keyArgToScratchKey('up arrow')).toBe('up arrow')
    expect(keyArgToScratchKey('right arrow')).toBe('right arrow')
    expect(keyArgToScratchKey('down arrow')).toBe('down arrow')
    expect(keyArgToScratchKey('enter')).toBe('enter')
  })

  test('space char becomes "space"; single chars upper-cased', () => {
    expect(keyArgToScratchKey(' ')).toBe('space')
    expect(keyArgToScratchKey('a')).toBe('A')
    expect(keyArgToScratchKey('A')).toBe('A')
    expect(keyArgToScratchKey('1')).toBe('1')
  })

  test('multi-char non-special strings use only the first character', () => {
    expect(keyArgToScratchKey('abc')).toBe('A')
    expect(keyArgToScratchKey('Space')).toBe('S')
    expect(keyArgToScratchKey('any')).toBe('A')
  })

  test('numeric args convert via ASCII / arrow codes', () => {
    expect(keyArgToScratchKey(65)).toBe('A')
    expect(keyArgToScratchKey(97)).toBe('9')
    expect(keyArgToScratchKey(48)).toBe('0')
    expect(keyArgToScratchKey(32)).toBe('space')
    expect(keyArgToScratchKey(37)).toBe('left arrow')
    expect(keyArgToScratchKey(38)).toBe('up arrow')
    expect(keyArgToScratchKey(39)).toBe('right arrow')
    expect(keyArgToScratchKey(40)).toBe('down arrow')
  })

  test('out-of-range numbers fall through to string conversion', () => {
    expect(keyArgToScratchKey(999)).toBe('9')
  })
})
