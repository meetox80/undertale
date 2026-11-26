import { Unzip, UnzipInflate } from "../vendor/fflate.js";

export const STORE = "store";
export const LIST = "list";

export const GAMES = {
  undertale: { name: "Undertale", store: "https://store.steampowered.com/app/391540/Undertale/" },
  deltarune: { name: "Deltarune", store: "https://store.steampowered.com/app/1671210/DELTARUNE/" },
};
export const SLOTS = Object.keys(GAMES);

const MAX_LISTED = 20000;

export function classifyPath(path) {
  const name = path.toLowerCase().split("/").at(-1);

  if (name === "data.win") return STORE;
  if (/\.(ogg|wav|mp4|dat|json)$/.test(name)) return STORE;
  if (/\.(ini|nfo)$/.test(name)) return STORE;
  if (/^steam(client|_api).*\.dll$/.test(name)) return STORE;
  return LIST;
}

function baseName(path) {
  return path.slice(path.lastIndexOf("/") + 1);
}

function dirName(path) {
  return path.slice(0, Math.max(0, path.lastIndexOf("/")));
}

function depth(path) {
  return path ? path.split("/").length : 0;
}

function chapterFolders(paths) {
  const folders = new Set();
  for (const path of paths) {
    const parts = path.split("/");
    const at = parts.indexOf("chapter1_windows");
    if (at >= 0 && at < parts.length - 1) folders.add(parts.slice(0, at).join("/"));
  }
  return [...folders];
}

function dataFolders(paths, deltarune) {
  const folders = new Set();
  for (const path of paths) {
    if (baseName(path) !== "data.win") continue;
    const folder = dirName(path);
    if (!deltarune.some((root) => !root || folder === root || folder.startsWith(`${root}/`))) folders.add(folder);
  }
  return [...folders];
}

function bestFolder(folders, paths, marker, name) {
  const score = (folder) => [
    paths.has(folder ? `${folder}/${marker}` : marker) ? 0 : 1,
    name.test(baseName(folder)) ? 0 : 1,
    depth(folder),
  ];
  return folders.sort((a, b) => {
    const [first, second] = [score(a), score(b)];
    return first[0] - second[0] || first[1] - second[1] || first[2] - second[2] || a.localeCompare(b);
  })[0];
}

function gameIn(files, folder, fallbackName) {
  const prefix = folder ? `${folder}/` : "";
  const parts = folder.split("/").filter(Boolean);
  const root = parts.pop() ?? fallbackName;
  const parent = parts.pop() ?? "library";
  const game = { root, parent, files: [], listed: [], siblings: [] };

  for (const file of files) {
    if (!file.path.startsWith(prefix)) {
      if (folder && dirName(file.path) === dirName(folder) && /\.(url|txt|nfo)$/i.test(file.path)) game.siblings.push(baseName(file.path));
      continue;
    }
    const path = file.path.slice(prefix.length);
    if (classifyPath(path) === STORE) game.files.push({ path, blob: file.blob });
    else if (game.listed.length < MAX_LISTED) game.listed.push(path);
  }

  return game;
}

export function findGames(files) {
  const paths = new Set(files.map((file) => file.path));
  const deltarune = chapterFolders(paths);
  const undertale = dataFolders(paths, deltarune);
  const found = {};

  if (undertale.length > 0) found.undertale = gameIn(files, bestFolder(undertale, paths, "mus_menu0.ogg", /undertale/i), "Undertale");
  if (deltarune.length > 0) found.deltarune = gameIn(files, bestFolder(deltarune, paths, "chapter1_windows/data.win", /deltarune/i), "DELTARUNE");

  return found;
}

export function missingGameParts(slot, paths) {
  const lower = paths.map((path) => path.toLowerCase());
  const has = (pattern) => lower.some((path) => pattern.test(path));
  const required = {
    undertale: [
      ["data.win", /^data\.win$/],
      ["the music files", /^mus_[^/]*\.ogg$/],
    ],
    deltarune: [
      ["chapter1_windows/data.win", /^chapter1_windows\/data\.win$/],
      ["the mus folder", /^mus\//],
    ],
  };
  return required[slot].filter(([, pattern]) => !has(pattern)).map(([name]) => name);
}

export function filesFromInput(fileList) {
  return [...fileList].map((file) => ({ path: file.webkitRelativePath || file.name, blob: file }));
}

function readDirectoryBatch(reader) {
  return new Promise((resolve, reject) => reader.readEntries(resolve, reject));
}

function fileOfEntry(entry) {
  return new Promise((resolve, reject) => entry.file(resolve, reject));
}

async function walk(entry, prefix, out, onProgress) {
  const path = prefix ? `${prefix}/${entry.name}` : entry.name;

  if (entry.isFile) {
    out.push({ path, blob: await fileOfEntry(entry) });
    if (out.length % 200 === 0) onProgress(out.length);
    return;
  }

  const reader = entry.createReader();
  for (;;) {
    const batch = await readDirectoryBatch(reader);
    if (batch.length === 0) break;
    for (const child of batch) await walk(child, path, out, onProgress);
  }
}

export function entriesFromDrop(items) {
  return [...items].map((item) => item.webkitGetAsEntry()).filter(Boolean);
}

export async function filesFromDrop(entries, onProgress, onZip) {
  const out = [];
  for (const entry of entries) {
    if (entry.isFile && isZip(entry)) out.push(...(await filesFromZip(await fileOfEntry(entry), onZip)));
    else await walk(entry, "", out, onProgress);
  }
  return out;
}

export function isZip(file) {
  return file.name.toLowerCase().endsWith(".zip");
}

export async function filesFromZip(zipFile, onProgress) {
  const out = [];
  const pending = [];
  const folder = zipFile.name.replace(/\.zip$/i, "");

  const unzip = new Unzip((entry) => {
    const name = entry.name.replace(/\\/g, "/");
    if (name.endsWith("/")) return;
    const path = `${folder}/${name}`;

    if (classifyPath(path) === LIST) {
      out.push({ path, blob: new Blob() });
      return;
    }

    const chunks = [];
    pending.push(
      new Promise((resolve, reject) => {
        entry.ondata = (error, chunk, final) => {
          if (error) return reject(error);
          chunks.push(new Blob([chunk]));
          if (final) {
            out.push({ path, blob: new Blob(chunks) });
            resolve();
          }
        };
      }),
    );
    entry.start();
  });
  unzip.register(UnzipInflate);

  const reader = zipFile.stream().getReader();
  let read = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    unzip.push(value);
    read += value.length;
    onProgress(zipFile.name, read / zipFile.size);
  }
  unzip.push(new Uint8Array(0), true);
  await Promise.all(pending);

  return out;
}
