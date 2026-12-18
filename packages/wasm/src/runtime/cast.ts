export type ScratchValue = number | string | boolean | null | undefined

export const LIST_ALL = 'ALL'
export const LIST_INVALID = 'INVALID'

export function toNumber(value: unknown): number {
  if (typeof value === 'number') {
    if (Number.isNaN(value)) {
      return 0
    }
    return value
  }
  const n = Number(value)
  if (Number.isNaN(n)) {
    return 0
  }
  return n
}

export function toBoolean(value: unknown): boolean {
  if (typeof value === 'boolean') {
    return value
  }
  if (typeof value === 'string') {
    if (value === '' || value === '0' || value.toLowerCase() === 'false') {
      return false
    }
    return true
  }
  return Boolean(value)
}

export function toString(value: unknown): string {
  return String(value)
}

export function isWhiteSpace(val: unknown): boolean {
  return val === null || (typeof val === 'string' && val.trim().length === 0)
}

export function compare(v1: unknown, v2: unknown): number {
  let n1 = Number(v1)
  let n2 = Number(v2)
  if (n1 === 0 && isWhiteSpace(v1)) {
    n1 = NaN
  } else if (n2 === 0 && isWhiteSpace(v2)) {
    n2 = NaN
  }
  if (Number.isNaN(n1) || Number.isNaN(n2)) {
    const s1 = String(v1).toLowerCase()
    const s2 = String(v2).toLowerCase()
    if (s1 < s2) {
      return -1
    } else if (s1 > s2) {
      return 1
    }
    return 0
  }
  if ((n1 === Infinity && n2 === Infinity) || (n1 === -Infinity && n2 === -Infinity)) {
    return 0
  }
  return n1 - n2
}

export function isInt(val: unknown): boolean {
  if (typeof val === 'number') {
    if (Number.isNaN(val)) {
      return true
    }
    return val === parseInt(String(val), 10)
  } else if (typeof val === 'boolean') {
    return true
  } else if (typeof val === 'string') {
    return val.indexOf('.') < 0
  }
  return false
}

export function toListIndex(
  index: unknown,
  length: number,
  acceptAll: boolean,
): number | 'ALL' | 'INVALID' {
  if (typeof index !== 'number') {
    if (index === 'all') {
      return acceptAll ? 'ALL' : 'INVALID'
    }
    if (index === 'last') {
      if (length > 0) {
        return length
      }
      return 'INVALID'
    } else if (index === 'random' || index === 'any') {
      if (length > 0) {
        return 1 + Math.floor(Math.random() * length)
      }
      return 'INVALID'
    }
  }
  const i = Math.floor(toNumber(index))
  if (i < 1 || i > length) {
    return 'INVALID'
  }
  return i
}

export function clamp(n: number, min: number, max: number): number {
  return Math.min(Math.max(n, min), max)
}

export function wrapClamp(n: number, min: number, max: number): number {
  const range = max - min + 1
  return n - Math.floor((n - min) / range) * range
}

export function limitPrecision(n: number): number {
  const rounded = Math.round(n)
  if (Math.abs(n - rounded) < 1e-9) {
    return rounded
  }
  return n
}

export function scratchMod(a: number, b: number): number {
  let result = a % b
  if (result / b < 0) result += b
  return result
}

export function scratchSin(deg: number): number {
  return parseFloat(Math.sin((Math.PI * deg) / 180).toFixed(10))
}

export function scratchCos(deg: number): number {
  return parseFloat(Math.cos((Math.PI * deg) / 180).toFixed(10))
}

export function scratchTan(deg: number): number {
  const angle = deg % 360
  switch (angle) {
    case -270:
    case 90:
      return Infinity
    case -90:
    case 270:
      return -Infinity
    default:
      return parseFloat(Math.tan((Math.PI * angle) / 180).toFixed(10))
  }
}

export function formatBubbleText(val: unknown): string {
  if (val === '') return ''
  let text: unknown = val
  if (typeof text === 'number' && Math.abs(text) >= 0.01 && text % 1 !== 0) {
    text = text.toFixed(2)
  }
  return String(text).slice(0, 330)
}

const SPECIAL_KEY_NAMES = [
  'space',
  'left arrow',
  'up arrow',
  'right arrow',
  'down arrow',
  'enter',
] as const

export function keyArgToScratchKey(key: unknown): string {
  if (typeof key === 'number') {
    if (key >= 48 && key <= 90) {
      return String.fromCharCode(key)
    }
    switch (key) {
      case 32:
        return 'space'
      case 37:
        return 'left arrow'
      case 38:
        return 'up arrow'
      case 39:
        return 'right arrow'
      case 40:
        return 'down arrow'
    }
  }
  let s = toString(key)
  const domKeyMap: Record<string, string> = {
    ArrowLeft: 'left arrow',
    ArrowUp: 'up arrow',
    ArrowRight: 'right arrow',
    ArrowDown: 'down arrow',
    Enter: 'enter',
  }
  if (domKeyMap[s]) return domKeyMap[s]
  if ((SPECIAL_KEY_NAMES as readonly string[]).includes(s)) {
    return s
  }
  if (s.length > 1) {
    s = s[0]!
  }
  if (s === ' ') {
    return 'space'
  }
  return s.toUpperCase()
}
