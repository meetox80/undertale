import { readMovie } from "./mp4.js";
import { MemoryDirectory, SyncAccessFile, WasiProcess } from "./wasi.js";

const OUTPUTS = {
  psp: { name: "undertale.pak", path: "PSP/GAME/UNDERTALE/undertale.pak", args: ["-o", "/out"] },
  vita: { name: "undertale.pak", path: "data/undertale/undertale.pak", args: ["-o", "/out"] },
  "3ds": { name: "undertale.pak", path: "3ds/undertale/undertale.pak", args: ["-o", "/out"] },
  wii: { name: "undertale.pak", path: "apps/undertale/undertale.pak", args: ["-o", "/out"] },
  wiiu: { name: "undertale.pak", path: "wiiu/apps/undertale/undertale.pak", args: ["-o", "/out"] },
  ps3: { name: "undertale.pkg", path: "undertale.pkg", args: ["-o", "/out/undertale.pkg"], zipped: false },
  ps2: { name: "undertale.iso", path: "undertale.iso", args: ["-o", "/out/undertale.iso"], zipped: false },
  xbox360: { name: "undertale.pak", path: "undertale/undertale.pak", args: ["-o", "/out"] },
};
const MOVIES_DIR = "movies-done";
const MAX_PENDING_FRAMES = 8;

const CRC_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    table[n] = c >>> 0;
  }
  return table;
})();

function crc32(handle, size) {
  const chunk = new Uint8Array(4 << 20);
  let crc = 0xffffffff;
  for (let at = 0; at < size; ) {
    const got = handle.read(chunk, { at });
    if (got <= 0) break;
    for (let i = 0; i < got; i++) crc = CRC_TABLE[(crc ^ chunk[i]) & 0xff] ^ (crc >>> 8);
    at += got;
  }
  return (crc ^ 0xffffffff) >>> 0;
}

async function openOutput(name) {
  const root = await navigator.storage.getDirectory();
  const file = await root.getFileHandle(name, { create: true });
  const handle = await file.createSyncAccessHandle();
  handle.truncate(0);
  return handle;
}

function gameDirectory(games) {
  const root = new MemoryDirectory();
  const folders = [];
  root.makeDirectories(["out"]);

  for (const [slot, game] of Object.entries(games)) {
    const parent = `game/${slot}/${game.parent}`;
    const folder = `${parent}/${game.root}`;
    for (const file of game.files) root.addFile(`${folder}/${file.path}`, file.blob);
    for (const path of game.listed) root.addFile(`${folder}/${path}`, null);
    for (const name of game.siblings) root.addFile(`${parent}/${name}`, null);
    folders.push(`/${folder}`);
  }

  return { root, folders };
}

function collectFiles(directory, prefix, out) {
  for (const [name, node] of directory.children) {
    const path = prefix ? `${prefix}/${name}` : name;
    if (node.isDirectory) collectFiles(node, path, out);
    else if (!(node instanceof SyncAccessFile)) out.push({ path, blob: new Blob([node.contents()]) });
  }
  return out;
}

function runBuilder(module, args, env, root) {
  const process = new WasiProcess({
    args: ["undertale-builder", ...args],
    env,
    root,
    onLine: (line) => self.postMessage({ type: "line", line }),
  });
  return process.run(module);
}

function extractTheme({ module, games }) {
  const { root, folders } = gameDirectory(games);
  const code = runBuilder(module, [...folders, "--theme", "/out/theme"], {}, root);
  const files = code === 0 ? collectFiles(root.find(["out", "theme"]), "", []) : [];
  self.postMessage({ type: "done", code, files });
}

function checkGames({ module, games, env }) {
  const { root, folders } = gameDirectory(games);
  self.postMessage({ type: "done", code: runBuilder(module, [...folders, "--check"], env, root) });
}

function moviePreset({ module, target }) {
  self.postMessage({ type: "done", code: runBuilder(module, ["--target", target, "--movie-preset"], {}, new MemoryDirectory()) });
}

function frameTable(movie, width, height, rate, sizes) {
  const header = new DataView(new ArrayBuffer(24 + (sizes.length + 1) * 4));
  [..."UTV1"].forEach((letter, i) => header.setUint8(i, letter.charCodeAt(0)));
  [width, height, movie.width, movie.height].forEach((value, i) => header.setUint16(4 + i * 2, value, true));
  [rate.num, rate.den, sizes.length].forEach((value, i) => header.setUint32(12 + i * 4, value, true));

  let offset = header.byteLength;
  sizes.forEach((size, i) => {
    header.setUint32(24 + i * 4, offset, true);
    offset += size;
  });
  header.setUint32(24 + sizes.length * 4, offset, true);
  return header.buffer;
}

async function convertMovie({ movie: blob, preset, name }) {
  const output = await openOutput(name);
  let converted;
  try {
    converted = await writeFrames(blob, preset, output);
    output.flush();
  } finally {
    output.close();
  }
  const root = await navigator.storage.getDirectory();
  const frames = await (await root.getFileHandle(name)).getFile();
  self.postMessage({ type: "done", code: 0, utv: new Blob([converted.table, frames]), hasAudio: converted.hasAudio });
}

async function writeFrames(blob, preset, output) {
  const buffer = await blob.arrayBuffer();
  const movie = readMovie(buffer);
  if (typeof VideoDecoder === "undefined") throw new Error("this browser can't decode video");
  const config = { codec: movie.codec, description: movie.description, codedWidth: movie.width, codedHeight: movie.height };
  if (!(await VideoDecoder.isConfigSupported(config)).supported) throw new Error("this browser has no H.264 decoder");

  const width = Math.min(preset.width, movie.width) & ~1;
  const height = Math.ceil((movie.height * width) / movie.width);
  const rate = movie.rate.num / movie.rate.den > preset.fps ? { num: preset.fps, den: 1 } : movie.rate;
  const framesPerSecond = rate.num / rate.den;
  const total = Math.max(1, Math.round(movie.seconds * framesPerSecond));

  const canvas = new OffscreenCanvas(width, height);
  const context = canvas.getContext("2d", { alpha: false });
  context.imageSmoothingQuality = "high";

  const sizes = [];
  let filled = 0;
  let position = 0;
  let encoding = 0;
  let writing = Promise.resolve();
  let current = null;
  let currentSlot = 0;
  let failure = null;

  const writeFrame = async (jpeg, repeats) => {
    try {
      const bytes = new Uint8Array(await (await jpeg).arrayBuffer());
      for (let i = 0; i < repeats && !failure; i++) {
        position += output.write(bytes, { at: position });
        sizes.push(bytes.length);
        if (sizes.length % 30 === 0) self.postMessage({ type: "line", line: `frames ${sizes.length}/${total}` });
      }
    } catch (error) {
      failure ??= error;
    } finally {
      encoding--;
    }
  };

  const writeFramesUntil = (slot) => {
    if (!current || slot <= filled) return;
    context.drawImage(current, 0, 0, width, height);
    encoding++;
    const jpeg = canvas.convertToBlob({ type: "image/jpeg", quality: preset.quality / 100 });
    const repeats = slot - filled;
    filled = slot;
    writing = writing.then(() => writeFrame(jpeg, repeats));
  };

  const decoder = new VideoDecoder({
    output: (frame) => {
      const slot = Math.round((frame.timestamp / 1e6) * framesPerSecond);
      writeFramesUntil(Math.min(slot, total));
      current?.close();
      current = frame;
      currentSlot = slot;
    },
    error: (error) => {
      failure ??= error;
    },
  });
  decoder.configure(config);

  for (const sample of movie.samples) {
    while (!failure && (decoder.decodeQueueSize > 8 || encoding > MAX_PENDING_FRAMES)) {
      await new Promise((resolve) => setTimeout(resolve, 2));
    }
    if (failure) throw failure;
    decoder.decode(
      new EncodedVideoChunk({
        type: sample.key ? "key" : "delta",
        timestamp: Math.round((sample.time / movie.timescale) * 1e6),
        data: new Uint8Array(buffer, sample.offset, sample.size),
      }),
    );
  }
  await decoder.flush();
  if (failure) throw failure;
  writeFramesUntil(Math.max(total, currentSlot + 1));
  current?.close();
  decoder.close();
  await writing;
  if (failure) throw failure;
  if (sizes.length === 0) throw new Error("no frames came out of the movie");

  return { table: frameTable(movie, width, height, rate, sizes), hasAudio: movie.hasAudio };
}

async function build({ module, games, env, movies, target, engine }) {
  const spec = OUTPUTS[target];
  const output = await openOutput(spec.name);
  try {
    const { root, folders } = gameDirectory(games);
    root.addNode(`out/${spec.path}`, new SyncAccessFile(output));
    for (const file of engine) root.addFile(`engine/${file.name}`, file.blob);
    const args = [...folders, "--target", target, ...spec.args, "--engine", `/engine/${engine[0].name}`];
    if (games.deltarune) {
      root.makeDirectories([MOVIES_DIR]);
      for (const file of movies) root.addFile(`${MOVIES_DIR}/${file.path}`, file.blob);
      args.push("--movies-from", `/${MOVIES_DIR}`);
    }

    const code = runBuilder(module, args, env, root);
    output.flush();
    const size = output.getSize();
    if (code !== 0 || size === 0) {
      self.postMessage({ type: "done", code: code || 2 });
      return;
    }
    const extras = collectFiles(root.find(["out"]), "", []);
    let crc = 0;
    if (spec.zipped !== false) {
      self.postMessage({ type: "line", line: "status 999 Checking the output" });
      crc = crc32(output, size);
    }
    self.postMessage({ type: "done", code, output: spec.name, path: spec.path, size, crc, extras });
  } finally {
    output.close();
  }
}

self.onmessage = async (event) => {
  try {
    if (event.data.theme) extractTheme(event.data);
    else if (event.data.check) checkGames(event.data);
    else if (event.data.movie) await convertMovie(event.data);
    else if (event.data.preset) moviePreset(event.data);
    else await build(event.data);
  } catch (error) {
    const message = error?.name ? `${error.name}: ${error.message}` : String(error);
    const stack = String(error?.stack ?? "").split("\n").map((line) => line.trim());
    self.postMessage({ type: "crash", message, stack: stack.filter((line) => line && line !== message) });
  }
};
