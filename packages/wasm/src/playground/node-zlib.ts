import { unzlibSync } from 'fflate'

export function inflateSync(data: Uint8Array): Uint8Array {
  return unzlibSync(data)
}

export default { inflateSync }
