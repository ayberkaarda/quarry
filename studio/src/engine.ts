/** What the compiled engine exports. */
interface Module {
  _quarry_version(): number;
  UTF8ToString(address: number): string;
}

export interface Engine {
  version(): string;
}

/** Loads the engine that lies next to the page. */
export async function loadEngine(address: string): Promise<Engine> {
  const { default: create } = (await import(/* @vite-ignore */ address)) as { default: () => Promise<Module> };
  const module = await create();
  return { version: () => module.UTF8ToString(module._quarry_version()) };
}
