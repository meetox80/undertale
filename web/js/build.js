import { clearMovies, movieFramesName } from "./storage.js";

export const CONSOLES = {
  psp: { name: "PSP", engine: ["EBOOT.PBP"] },
  vita: { name: "PS Vita", engine: ["eboot.bin", "param.sfo"] },
  "3ds": { name: "3DS", engine: ["undertale.3dsx", "undertale-forwarder.elf"] },
  wii: { name: "Wii", engine: ["undertale.dol"] },
  wiiu: { name: "Wii U", engine: ["undertale.rpx"] },
  ps2: { name: "PS2", engine: ["UNDERTALE.ELF"] },
  ps3: { name: "PS3", engine: ["EBOOT.BIN"] },
  xbox360: { name: "Xbox 360", engine: ["xenon.elf"] },
};

const BUILDER_FILE = "undertale-builder.wasm";
const MOVIES = { from: 0.02, to: 0.36, text: "Converting Deltarune's movies" };
const MAX_MOVIE_WORKERS = matchMedia("(pointer: coarse)").matches ? 1 : 4;
const MOVIE_FILE = /\.mp4$/i;
const CRACKED = /this copy of (Undertale|Deltarune) looks cracked: (.*)$/;

function siteFile(path) {
  return new URL(`../${path}`, import.meta.url);
}

async function fetchFile(path, onBytes) {
  const response = await fetch(siteFile(path), { cache: "no-cache" });
  if (!response.ok) throw new Error(`${path} answered ${response.status}`);
  const reader = response.body.getReader();
  const chunks = [];
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    chunks.push(value);
    onBytes(value.length);
  }
  return new Blob(chunks);
}

function megabytes(bytes) {
  return (bytes / 1048576).toFixed(1);
}

function timeLeft(started, fraction) {
  const elapsed = (performance.now() - started) / 1000;
  if (fraction < 0.04 || elapsed < 8) return "";
  const seconds = (elapsed * (1 - fraction)) / fraction;
  if (seconds < 50) return ", less than a minute left";
  const minutes = Math.round(seconds / 60);
  return minutes === 1 ? ", about a minute left" : `, about ${minutes} minutes left`;
}

function crackIn(lines) {
  const found = lines.map((line) => line.match(CRACKED)).find(Boolean);
  return found ? { slot: found[1].toLowerCase(), reason: found[2] } : null;
}

function newWorker() {
  return new Worker(new URL("./worker.js", import.meta.url), { type: "module" });
}

function ask(worker, message, onLine = () => {}) {
  return new Promise((resolve) => {
    worker.onmessage = ({ data }) => {
      if (data.type === "line") onLine(data.line);
      else resolve(data);
    };
    worker.onerror = (event) => resolve({ type: "crash", message: event.message || "the worker stopped" });
    worker.postMessage(message);
  });
}

function wavFile(audio) {
  const frames = audio.length;
  const left = audio.getChannelData(0);
  const right = audio.numberOfChannels > 1 ? audio.getChannelData(1) : left;
  const view = new DataView(new ArrayBuffer(44 + frames * 4));
  const writeText = (at, text) => [...text].forEach((letter, i) => view.setUint8(at + i, letter.charCodeAt(0)));
  const toSample = (value) => Math.round(Math.max(-1, Math.min(1, value)) * 32767);

  writeText(0, "RIFF");
  view.setUint32(4, 36 + frames * 4, true);
  writeText(8, "WAVEfmt ");
  view.setUint32(16, 16, true);
  view.setUint16(20, 1, true);
  view.setUint16(22, 2, true);
  view.setUint32(24, audio.sampleRate, true);
  view.setUint32(28, audio.sampleRate * 4, true);
  view.setUint16(32, 4, true);
  view.setUint16(34, 16, true);
  writeText(36, "data");
  view.setUint32(40, frames * 4, true);
  for (let i = 0; i < frames; i++) {
    view.setInt16(44 + i * 4, toSample(left[i]), true);
    view.setInt16(46 + i * 4, toSample(right[i]), true);
  }
  return new Blob([view.buffer]);
}

async function movieSound(blob) {
  const context = new OfflineAudioContext(2, 1, 44100);
  return wavFile(await context.decodeAudioData(await blob.arrayBuffer()));
}

export class Builder {
  constructor() {
    this.module = null;
    this.sizes = null;
    this.engines = new Map();
  }

  fileSizes() {
    this.sizes ??= fetch(siteFile("files.json"), { cache: "no-cache" })
      .then((response) => {
        if (!response.ok) throw new Error(`files.json answered ${response.status}`);
        return response.json();
      })
      .catch((error) => {
        this.sizes = null;
        throw error;
      });
    return this.sizes;
  }

  async download(paths, what, onProgress) {
    const sizes = await this.fileSizes();
    const total = paths.reduce((sum, path) => sum + sizes[path], 0);
    let received = 0;
    const report = () => onProgress(received / total, `Downloading ${what}: ${megabytes(Math.min(received, total))} of ${megabytes(total)} MB`);
    report();
    return Promise.all(
      paths.map((path) =>
        fetchFile(path, (bytes) => {
          received += bytes;
          report();
        }),
      ),
    );
  }

  compile(onProgress = () => {}) {
    this.module ??= this.download([BUILDER_FILE], "the builder", onProgress)
      .then(async ([blob]) => WebAssembly.compile(await blob.arrayBuffer()))
      .catch((error) => {
        this.module = null;
        throw error;
      });
    return this.module;
  }

  async engine(target, onProgress) {
    const { name, engine } = CONSOLES[target];
    if (!this.engines.has(target)) {
      const blobs = await this.download(
        engine.map((file) => `engines/${target}/${file}`),
        `the ${name} engine`,
        onProgress,
      );
      this.engines.set(
        target,
        engine.map((file, index) => ({ name: file, blob: blobs[index] })),
      );
    }
    return this.engines.get(target);
  }

  async run({ games, env, target, onProgress, onLine }) {
    const started = performance.now();
    const lines = [];
    const log = (line) => {
      lines.push(line);
      onLine(line);
    };

    let module;
    let engine;
    try {
      module = await this.compile((fraction, text) => onProgress(0.01 * fraction, text));
      engine = await this.engine(target, (fraction, text) => onProgress(0.01 + 0.01 * fraction, text));
    } catch (error) {
      return { ok: false, downloadFailed: true, message: String(error?.message ?? error), lines };
    }

    const movies = await this.convertMovies({ module, games, env, target, onProgress, log });
    if (movies.crack) return { ok: false, code: 3, crack: movies.crack, lines };
    const from = movies.count > 0 ? MOVIES.to : MOVIES.from;
    const result = await this.build({ module, games, env, target, engine, movies: movies.files, from, onProgress, log, lines });
    await clearMovies();
    return { ...result, missingMovies: movies.missing, seconds: (performance.now() - started) / 1000 };
  }

  async convertMovies({ module, games, env, target, onProgress, log }) {
    const queue = (games.deltarune?.files ?? []).filter((file) => MOVIE_FILE.test(file.path)).sort((a, b) => b.blob.size - a.blob.size);
    const count = queue.length;
    const result = { count, files: [], missing: [], crack: null };
    if (count === 0) return result;

    const checker = newWorker();
    const checkLines = [];
    const check = await ask(checker, { check: true, module, games, env }, (line) => checkLines.push(line));
    const presetLines = [];
    await ask(checker, { preset: true, module, target }, (line) => presetLines.push(line));
    checker.terminate();
    if (check.code === 3) {
      checkLines.forEach(log);
      return { ...result, crack: crackIn(checkLines) };
    }
    const [width, fps, quality] = (presetLines[0] ?? "").split(" ").map(Number);
    const preset = { width, fps, quality };

    const totalBytes = queue.reduce((sum, movie) => sum + movie.blob.size, 0) || 1;
    const progress = new Map(queue.map((movie) => [movie, 0]));
    const started = performance.now();
    let finished = 0;

    const report = () => {
      let fraction = 0;
      for (const [movie, done] of progress) fraction += (movie.blob.size / totalBytes) * done;
      onProgress(MOVIES.from + (MOVIES.to - MOVIES.from) * fraction, `${MOVIES.text}: ${finished} of ${count}${timeLeft(started, fraction)}`);
    };

    const convert = async (movie, name) => {
      const worker = newWorker();
      const converted = await ask(worker, { movie: movie.blob, preset, name }, (line) => {
        const frames = line.match(/^frames (\d+)\/(\d+)$/);
        if (!frames) return;
        progress.set(movie, Math.min(1, Number(frames[1]) / Number(frames[2])));
        report();
      });
      worker.terminate();

      if (converted.type !== "done") {
        result.missing.push(movie.path.split("/").pop());
        log(`  ${movie.path}: ${converted.message}`);
        return;
      }
      const base = `deltarune/${movie.path.replace(MOVIE_FILE, "")}`;
      result.files.push({ path: `${base}.utv`, blob: converted.utv });
      if (converted.hasAudio) {
        try {
          result.files.push({ path: `${base}.wav`, blob: await movieSound(movie.blob) });
        } catch (error) {
          log(`  ${movie.path}: its sound couldn't be decoded (${error.message ?? error})`);
        }
      }
      log(`  ${movie.path}`);
    };

    const lane = async () => {
      while (queue.length > 0) {
        const movie = queue.shift();
        await convert(movie, movieFramesName(count - queue.length));
        progress.set(movie, 1);
        finished++;
        report();
      }
    };

    log("movies");
    report();
    await clearMovies();
    const lanes = Math.max(1, Math.min(MAX_MOVIE_WORKERS, navigator.hardwareConcurrency || 4, count));
    await Promise.all(Array.from({ length: lanes }, lane));
    return result;
  }

  async build({ module, games, env, target, engine, movies, from, onProgress, log, lines }) {
    const worker = newWorker();
    onProgress(from, "Reading your games...");

    const data = await ask(worker, { module, games, env, target, engine, movies }, (line) => {
      const status = line.match(/^status (\d+) (.*)$/);
      if (status) onProgress(from + (1 - from) * (Number(status[1]) / 1000), status[2]);
      else if (!/^\s+(progress|frames) \d/.test(line)) log(line);
    });

    worker.terminate();

    if (data.type === "crash") {
      [data.message, ...(data.stack ?? []).map((line) => `  ${line}`)].forEach(log);
      return { ok: false, crashed: true, message: data.message, lines };
    }
    return {
      ok: data.code === 0 && Boolean(data.output),
      code: data.code,
      output: data.output ? { name: data.output, path: data.path, size: data.size, crc: data.crc, extras: data.extras } : null,
      crack: data.code === 3 ? crackIn(lines) : null,
      lines,
    };
  }
}
