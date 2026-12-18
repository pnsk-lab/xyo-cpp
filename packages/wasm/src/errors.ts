export class CompileError extends Error {
  readonly opcode?: string
  readonly blockId?: string

  constructor(message: string, opts?: { opcode?: string; blockId?: string }) {
    super(message)
    this.name = 'CompileError'
    this.opcode = opts?.opcode
    this.blockId = opts?.blockId
  }
}
