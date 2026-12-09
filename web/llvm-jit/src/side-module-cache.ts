import type { RuntimeIR } from './runtime-ir';

const databaseName = 'xyo-llvm-side-module-cache';
const storeName = 'side-modules';
const schema = 'xyo-webport-side-cache-v3';

export interface CachedSideModule {
  side: Uint8Array;
  ir: RuntimeIR;
}

function openDatabase(): Promise<IDBDatabase | undefined> {
  if (!('indexedDB' in globalThis)) return Promise.resolve(undefined);
  return new Promise(resolve => {
    try {
      const request = indexedDB.open(databaseName, 1);
      request.onupgradeneeded = () => {
        const db = request.result;
        if (!db.objectStoreNames.contains(storeName)) db.createObjectStore(storeName);
      };
      request.onsuccess = () => resolve(request.result);
      request.onerror = () => resolve(undefined);
      request.onblocked = () => resolve(undefined);
    } catch { resolve(undefined); }
  });
}

export class SideModuleCache {
  private dbPromise: Promise<IDBDatabase | undefined> | undefined;
  private readonly memory = new Map<string, CachedSideModule>();
  hits = 0;

  private db(): Promise<IDBDatabase | undefined> {
    this.dbPromise ??= openDatabase();
    return this.dbPromise;
  }

  async key(sb3: Uint8Array, descriptor: string, target: number, hat: string): Promise<string | undefined> {
    if (!crypto?.subtle) return undefined;
    const suffix = new TextEncoder().encode(`\0${schema}\0${descriptor}\0${target}\0${hat}`);
    const bytes = new Uint8Array(sb3.length + suffix.length);
    bytes.set(sb3, 0);
    bytes.set(suffix, sb3.length);
    const digest = await crypto.subtle.digest('SHA-256', bytes);
    return [...new Uint8Array(digest)].map(x => x.toString(16).padStart(2, '0')).join('');
  }

  async get(key: string | undefined): Promise<CachedSideModule | undefined> {
    if (!key) return undefined;
    const local = this.memory.get(key);
    if (local) { ++this.hits; return local; }
    const db = await this.db();
    if (!db) return undefined;
    return new Promise(resolve => {
      try {
        const transaction = db.transaction(storeName, 'readonly');
        const request = transaction.objectStore(storeName).get(key);
        request.onsuccess = () => {
          const value = request.result as { schema?: string; side?: Uint8Array; ir?: RuntimeIR } | undefined;
          if (value?.schema === schema && value.side instanceof Uint8Array &&
              value.ir && Array.isArray(value.ir.slots)) {
            const cached = { side: value.side, ir: value.ir };
            this.memory.set(key, cached);
            ++this.hits;
            resolve(cached);
          } else resolve(undefined);
        };
        request.onerror = () => resolve(undefined);
      } catch { resolve(undefined); }
    });
  }

  async put(key: string | undefined, value: CachedSideModule): Promise<void> {
    if (!key) return;
    this.memory.set(key, value);
    const db = await this.db();
    if (!db) return;
    await new Promise<void>(resolve => {
      try {
        const transaction = db.transaction(storeName, 'readwrite');
        transaction.objectStore(storeName).put({ schema, side: value.side, ir: value.ir }, key);
        transaction.oncomplete = () => resolve();
        transaction.onerror = () => resolve();
        transaction.onabort = () => resolve();
      } catch { resolve(); }
    });
  }
}
