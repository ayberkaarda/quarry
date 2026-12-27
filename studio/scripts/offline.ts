// Two files that only a build has: the licences of what is in it, and the worker that makes it work without a network.
import { createHash } from "node:crypto";
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { dirname, join, relative } from "node:path";
import type { Plugin } from "vite";

/** Packages whose files are in the page but not among its modules. */
const fromStyles = ["tailwindcss", "@fontsource-variable/instrument-sans", "@fontsource-variable/sofia-sans-condensed", "@fontsource-variable/spline-sans-mono"];
const permitted = new Set(["MIT", "OFL-1.1", "ISC", "Apache-2.0", "BSD-2-Clause", "BSD-3-Clause", "0BSD"]);

interface Package {
  name: string;
  version: string;
  license: string;
}

/** The folder of the package that a file belongs to. */
function packageOf(file: string): string | null {
  if (!file.includes("node_modules")) return null;
  for (let folder = dirname(file); folder.includes("node_modules"); folder = dirname(folder)) {
    const description = join(folder, "package.json");
    if (existsSync(description) && "version" in (JSON.parse(readFileSync(description, "utf8")) as object)) return folder;
  }
  return null;
}

function licences(root: string, folders: Iterable<string>): string {
  const parts = [...folders].map((folder) => {
    const { name, version, license } = JSON.parse(readFileSync(join(folder, "package.json"), "utf8")) as Package;
    if (!permitted.has(license)) throw new Error(`${name} has the licence ${license}, which nobody has looked at`);
    const file = readdirSync(folder).find((one) => /^licen[cs]e/i.test(one));
    if (!file) throw new Error(`${name} has no text of its licence`);
    const text = readFileSync(join(folder, file), "utf8").replaceAll("\r\n", "\n").trim();
    return { name, text: `${name} ${version}, ${license}\n\n${text}` };
  });
  parts.sort((a, b) => a.name.localeCompare(b.name));
  const engine = readFileSync(join(root, "scripts/engine-licences.txt"), "utf8").replaceAll("\r\n", "\n").trim();
  const line = "\n\n----\n\n";
  const own = "Quarry Studio is under the Apache License 2.0. It contains these works of others.";
  return [own, ...parts.map((part) => part.text), engine].join(line) + "\n";
}

function filesIn(folder: string): string[] {
  if (!existsSync(folder)) return [];
  return readdirSync(folder, { recursive: true, withFileTypes: true })
    .filter((entry) => entry.isFile())
    .map((entry) => join(entry.parentPath, entry.name));
}

/**
 * All files are fetched at the first visit. A new version is fetched on the side and used when the last tab of the
 * old one is closed, so that a page never has parts of two versions.
 */
const worker = (name: string, files: string[]) => `const name = ${JSON.stringify(name)};
const files = ${JSON.stringify(files)};

addEventListener("install", (event) => {
  const requests = files.map((file) => new Request(file, { cache: "no-cache" }));
  event.waitUntil(caches.open(name).then((cache) => cache.addAll(requests)));
});
addEventListener("activate", (event) => {
  const old = (key) => key.startsWith("quarry-") && key !== name;
  const clean = caches.keys().then((keys) => Promise.all(keys.filter(old).map((key) => caches.delete(key))));
  event.waitUntil(clean.then(() => clients.claim()));
});
addEventListener("fetch", (event) => {
  const { request } = event;
  if (request.method !== "GET" || new URL(request.url).origin !== location.origin) return;
  const wanted = request.mode === "navigate" ? "./" : request;
  event.respondWith(
    caches
      .open(name)
      .then((cache) => cache.match(wanted, { ignoreSearch: true, ignoreVary: true }))
      .then((found) => found ?? fetch(request)),
  );
});
`;

export function offline(): Plugin {
  let root = "";
  let publicFolder = "";
  return {
    name: "offline",
    apply: "build",
    configResolved(config) {
      root = config.root;
      publicFolder = config.publicDir;
    },
    generateBundle: {
      order: "post",
      handler(_, bundle) {
        const folders = new Set(fromStyles.map((name) => join(root, "node_modules", name)));
        for (const id of this.getModuleIds()) {
          const folder = packageOf(id.replace(/^\0/, "").replace(/\?.*$/, ""));
          if (folder) folders.add(folder);
        }
        const text = licences(root, folders);
        this.emitFile({ type: "asset", fileName: "licences.txt", source: text });

        const hash = createHash("sha256").update(text);
        const names = ["./", "licences.txt"];
        for (const [name, file] of Object.entries(bundle).sort(([a], [b]) => a.localeCompare(b))) {
          hash.update(name).update(file.type === "chunk" ? file.code : file.source);
          if (name !== "index.html") names.push(name);
        }
        for (const file of filesIn(publicFolder).sort()) {
          const name = relative(publicFolder, file).replaceAll("\\", "/");
          hash.update(name).update(readFileSync(file));
          names.push(name);
        }
        const version = `quarry-${hash.digest("hex").slice(0, 16)}`;
        this.emitFile({ type: "asset", fileName: "offline.js", source: worker(version, names) });
      },
    },
  };
}
