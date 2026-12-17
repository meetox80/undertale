const MOVIE_FRAMES = /^movie-\d+\.frames$/;

async function storageRoot() {
  if (!navigator.storage?.getDirectory) return null;
  try {
    return await navigator.storage.getDirectory();
  } catch {
    return null;
  }
}

export function movieFramesName(index) {
  return `movie-${index}.frames`;
}

export async function clearMovies() {
  const root = await storageRoot();
  if (!root) return;
  try {
    const names = [];
    for await (const name of root.keys()) if (MOVIE_FRAMES.test(name)) names.push(name);
    for (const name of names) await root.removeEntry(name);
  } catch {}
}

async function writeText(root, name, text) {
  const handle = await root.getFileHandle(name, { create: true });
  const writable = await handle.createWritable();
  await writable.write(text);
  await writable.close();
}

export async function saveGame(slot, game, onProgress) {
  const { files, listed, siblings, root: folder, parent } = game;
  const root = await storageRoot();
  if (!root) return null;

  const totalBytes = files.reduce((sum, file) => sum + file.blob.size, 0) || 1;
  const entries = [];
  let offset = 0;

  try {
    const handle = await root.getFileHandle(`${slot}.pack`, { create: true });
    const writable = await handle.createWritable();
    for (const file of files) {
      await writable.write(file.blob);
      entries.push({ path: file.path, offset, size: file.blob.size });
      offset += file.blob.size;
      onProgress(offset / totalBytes);
    }
    await writable.close();

    const index = { folder, parent, savedAt: new Date().toISOString(), entries, listed, siblings };
    await writeText(root, `${slot}.json`, JSON.stringify(index));
    navigator.storage.persist?.().catch(() => {});
    return index;
  } catch {
    await clearGame(slot);
    return null;
  }
}

export async function loadGame(slot) {
  const root = await storageRoot();
  if (!root) return null;

  try {
    const indexFile = await (await root.getFileHandle(`${slot}.json`)).getFile();
    const index = JSON.parse(await indexFile.text());
    const pack = await (await root.getFileHandle(`${slot}.pack`)).getFile();
    const files = index.entries.map((entry) => ({
      path: entry.path,
      blob: pack.slice(entry.offset, entry.offset + entry.size),
    }));
    return { root: index.folder, parent: index.parent, files, listed: index.listed, siblings: index.siblings, stored: true };
  } catch {
    return null;
  }
}

export async function clearGame(slot) {
  const root = await storageRoot();
  if (!root) return;
  for (const name of [`${slot}.pack`, `${slot}.json`]) {
    try {
      await root.removeEntry(name);
    } catch {}
  }
}
