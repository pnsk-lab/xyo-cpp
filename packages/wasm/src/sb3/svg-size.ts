export interface SvgLogicalSize {
  width: number
  height: number
}

function parseLength(value: string | undefined): number | null {
  if (!value) return null
  const trimmed = value.trim()
  if (trimmed.endsWith('%')) return null
  const parsed = Number.parseFloat(trimmed)
  return Number.isFinite(parsed) ? parsed : null
}

function attribute(tag: string, name: string): string | undefined {
  const match = tag.match(new RegExp(`(?:^|\\s)${name}\\s*=\\s*(["'])(.*?)\\1`, 'i'))
  return match?.[2]
}

function parseViewBox(value: string | undefined): { width: number; height: number } | null {
  if (!value) return null
  const parts = value
    .trim()
    .split(/[\s,]+/)
    .map((part) => Number.parseFloat(part))
  if (parts.length !== 4 || parts.some((part) => !Number.isFinite(part))) return null
  return { width: parts[2]!, height: parts[3]! }
}

export function svgLogicalSize(data: Uint8Array): SvgLogicalSize | null {
  const text = new TextDecoder().decode(data)
  const tag = text.match(/<svg\b[^>]*>/i)?.[0]
  if (!tag) return null
  const viewBox = parseViewBox(attribute(tag, 'viewBox'))
  const width = parseLength(attribute(tag, 'width')) ?? viewBox?.width
  const height = parseLength(attribute(tag, 'height')) ?? viewBox?.height
  if (width === undefined || height === undefined) return null
  return { width, height }
}
