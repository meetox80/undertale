import { Builder, CONSOLES } from "./build.js";
import { showCrackWarning } from "./crack-warning.js";
import { GAMES, SLOTS, entriesFromDrop, filesFromDrop, filesFromInput, filesFromZip, findGames, isZip, missingGameParts } from "./files.js";
import { clearGame, loadGame, saveGame } from "./storage.js";
import { Theme } from "./theme.js";

const CONSOLE_KEY = "undertale-console";
const PS2_BOOT_FILE = "UTDR_000.01";
const SECTOR = 2048;
const NO_MEMORY = /out of memory|allocate memory|allocation failed/i;

const ui = Object.fromEntries(
  [
    "games", "game-hint", "import-status", "import-bar", "import-text", "build", "build-status", "build-bar", "build-text",
    "log-box", "log", "build-error", "build-warning", "step-done", "download-psp-zip", "download-psp-eboot", "download-3ds-zip",
    "download-3ds-app", "download-3ds-cia", "download-ps2-iso", "download-ps2-usb", "download-ps3-pkg", "download-vita-vpk",
    "download-vita-data", "download-wii-zip", "download-wiiu-zip", "download-xbox360-zip",
  ].map((id) => [id.replace(/-(\w)/g, (_, c) => c.toUpperCase()), document.getElementById(id)]),
);

const consoleInputs = [...document.querySelectorAll('input[name="console"]')];

const fields = Object.fromEntries(
  SLOTS.map((slot) => {
    const root = document.querySelector(`[data-game="${slot}"]`);
    const names = ["drop", "pick-folder", "pick-zip", "game-ready", "game-summary", "game-error", "replace-game", "remove-game"];
    const parts = names.map((name) => [name.replace(/-(\w)/g, (_, c) => c.toUpperCase()), root.querySelector(`.${name}`)]);
    return [slot, { ...Object.fromEntries(parts), replacing: false }];
  }),
);

const state = {
  games: {},
  target: "psp",
  output: null,
  building: false,
  importing: 0,
};

let imports = Promise.resolve();

const builder = new Builder();
const theme = new Theme(builder);

function showProgress(status, bar, label, fraction, text, running = true) {
  status.hidden = false;
  bar.style.width = `${Math.round(Math.min(1, Math.max(0, fraction)) * 100)}%`;
  label.textContent = text;
  theme.progress(status, fraction, running);
}

function showImportProgress(fraction, text) {
  showProgress(ui.importStatus, ui.importBar, ui.importText, fraction, text);
}

function showBuildProgress(fraction, text, running = true) {
  showProgress(ui.buildStatus, ui.buildBar, ui.buildText, fraction, text, running);
}

function showUnpacking(name, fraction) {
  showImportProgress(fraction, `Unpacking ${name}: ${Math.round(fraction * 100)}%`);
}

function setError(element, message) {
  element.hidden = !message;
  element.textContent = message ?? "";
}

function readSavedConsole() {
  try {
    return localStorage.getItem(CONSOLE_KEY);
  } catch {
    return null;
  }
}

function saveConsole(target) {
  try {
    localStorage.setItem(CONSOLE_KEY, target);
  } catch {}
}

function presentSlots() {
  return SLOTS.filter((slot) => state.games[slot]);
}

function renderConsole() {
  for (const element of document.querySelectorAll("[data-console]")) element.hidden = element.dataset.console !== state.target;
  for (const input of consoleInputs) input.checked = input.value === state.target;
  document.title = `Undertale and Deltarune for ${CONSOLES[state.target].name}`;
  ui.stepDone.hidden = state.output?.target !== state.target;
}

function describeGame(slot) {
  const where = state.games[slot].stored ? "" : " (only for this visit; this browser can't keep it)";
  return `Ready${where}`;
}

function renderGame() {
  for (const slot of SLOTS) {
    const field = fields[slot];
    const game = state.games[slot];
    const empty = !game || field.replacing;
    field.drop.hidden = !empty;
    field.gameReady.hidden = empty;
    if (game) field.gameSummary.textContent = describeGame(slot);
  }
  ui.gameHint.hidden = !presentSlots().some((slot) => state.games[slot].stored);
  ui.build.disabled = presentSlots().length === 0 || state.building || state.importing > 0;
}

function checkGames(slot, found) {
  if (Object.keys(found).length === 0) {
    const marker = slot === "deltarune" ? "chapter1_windows" : "data.win";
    throw new Error(`There's no ${GAMES[slot].name} in there. Pick the folder with ${marker} in it.`);
  }
  for (const [name, game] of Object.entries(found)) {
    const missing = missingGameParts(name, game.files.map((file) => file.path));
    if (missing.length > 0) throw new Error(`This doesn't look like the ${GAMES[name].name} folder. Missing: ${missing.join(", ")}.`);
  }
}

async function keepGame(slot, game) {
  const megabytes = Math.round(game.files.reduce((sum, file) => sum + file.blob.size, 0) / 1048576);
  const index = await saveGame(slot, game, (fraction) =>
    showImportProgress(fraction, `Saving ${GAMES[slot].name} in this browser: ${Math.round(fraction * megabytes)} of ${megabytes} MB`),
  );
  state.games = { ...state.games, [slot]: { ...game, stored: Boolean(index) } };
}

async function importGame(slot, readFiles) {
  setError(fields[slot].gameError, "");
  showImportProgress(0, "Reading your files...");
  try {
    const found = findGames(await readFiles());
    checkGames(slot, found);
    for (const [name, game] of Object.entries(found)) {
      await keepGame(name, game);
      fields[name].replacing = false;
      setError(fields[name].gameError, "");
    }

    state.output = null;
    theme.progress(ui.importStatus, 1, false);
    ui.importStatus.hidden = true;
    renderGame();
    renderConsole();
    theme.wake(state.games, found[slot] ? slot : Object.keys(found)[0]).then(() => theme.greet(true));
  } catch (error) {
    theme.progress(ui.importStatus, 0, false);
    ui.importStatus.hidden = true;
    setError(fields[slot].gameError, error.message ?? String(error));
  }
}

function queueImport(slot, readFiles) {
  state.importing++;
  renderGame();
  imports = imports
    .then(() => importGame(slot, readFiles))
    .finally(() => {
      state.importing--;
      renderGame();
    });
}

async function runBuild(target, env) {
  ui.log.textContent = "";
  ui.logBox.hidden = false;
  setError(ui.buildError, "");
  setError(ui.buildWarning, "");
  showBuildProgress(0, "Getting ready...");

  return builder.run({
    target,
    games: state.games,
    env,
    onProgress: showBuildProgress,
    onLine: (line) => {
      ui.log.textContent += `${line}\n`;
    },
  });
}

function findExtra(suffix) {
  return state.output?.extras.find((extra) => extra.path.endsWith(suffix))?.blob ?? null;
}

function failureText(result) {
  if (result.downloadFailed) return `Couldn't download the builder. Check your connection and build again. (${result.message})`;
  const reason = result.message ?? result.lines.filter((line) => /error/i.test(line)).pop() ?? result.lines.at(-1) ?? "";
  if (NO_MEMORY.test(reason)) return "Your device ran out of memory. Close other tabs and apps, then build again.";
  if (result.crashed) return `The build crashed in this browser. Please try a current Chrome, Edge or Firefox. (${reason})`;
  return `The build failed. ${reason}`;
}

function finishBuild(target, result) {
  if (!result.ok) {
    showBuildProgress(0, "Stopped.", false);
    theme.warn();
    setError(ui.buildError, failureText(result));
    return;
  }

  state.output = { ...result.output, target };
  const bytes = result.output.size + result.output.extras.reduce((sum, extra) => sum + extra.blob.size, 0);
  const seconds = Math.round(result.seconds);
  const time = seconds < 90 ? `${seconds} seconds` : `${Math.round(seconds / 60)} minutes`;
  showBuildProgress(1, `Done in ${time}: ${(bytes / 1048576).toFixed(1)} MB`, false);
  if (result.missingMovies.length > 0) {
    setError(ui.buildWarning, `This browser couldn't convert these movies, so they're left out: ${result.missingMovies.join(", ")}. Chrome and Edge can convert them.`);
  }
  ui.download3dsCia.hidden = !findExtra(".cia");
  renderConsole();
  ui.stepDone.scrollIntoView({ behavior: "smooth", block: "start" });
  theme.celebrate();
}

function lockConsoles(locked) {
  for (const input of consoleInputs) input.disabled = locked;
}

function lockBuild(locked) {
  state.building = locked;
  ui.games.inert = locked;
  lockConsoles(locked);
  renderGame();
}

async function startBuild() {
  const target = state.target;
  lockBuild(true);
  state.output = null;
  renderConsole();

  try {
    let result = await runBuild(target, {});
    if (result.crack) {
      const { name, store } = GAMES[result.crack.slot];
      const accepted = await showCrackWarning({ name, store, reason: result.crack.reason });
      if (!accepted) {
        showBuildProgress(0, "Stopped. Buy the game on Steam, then build again.", false);
        return;
      }
      result = await runBuild(target, { UNDERTALE_CRACK_OK: "1" });
    }
    finishBuild(target, result);
  } catch (error) {
    showBuildProgress(0, "Stopped.", false);
    theme.warn();
    setError(ui.buildError, `Couldn't read the stored game files. Try choosing the game again. (${error.message ?? error})`);
  } finally {
    lockBuild(false);
  }
}

function download(blob, name) {
  const url = URL.createObjectURL(blob);
  const link = document.createElement("a");
  link.href = url;
  link.download = name;
  link.click();
  setTimeout(() => URL.revokeObjectURL(url), 60000);
}

async function outputFile() {
  const root = await navigator.storage.getDirectory();
  return (await root.getFileHandle(state.output.name)).getFile();
}

function zipRecord(signature, fields) {
  const size = fields.reduce((sum, [bytes]) => sum + bytes, 4);
  const view = new DataView(new ArrayBuffer(size));
  view.setUint32(0, signature, true);
  let at = 4;
  for (const [bytes, value] of fields) {
    if (bytes === 2) view.setUint16(at, value, true);
    else view.setUint32(at, value, true);
    at += bytes;
  }
  return new Uint8Array(view.buffer);
}

const CRC_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    table[n] = c >>> 0;
  }
  return table;
})();

async function blobCrc(blob) {
  const reader = blob.stream().getReader();
  let crc = 0xffffffff;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    for (let i = 0; i < value.length; i++) crc = CRC_TABLE[(crc ^ value[i]) & 0xff] ^ (crc >>> 8);
  }
  return (crc ^ 0xffffffff) >>> 0;
}

function storedZip(entries) {
  const now = new Date();
  const time = (now.getHours() << 11) | (now.getMinutes() << 5) | (now.getSeconds() >> 1);
  const date = ((now.getFullYear() - 1980) << 9) | ((now.getMonth() + 1) << 5) | now.getDate();
  const parts = [];
  const centrals = [];
  let offset = 0;
  for (const { path, blob, crc } of entries) {
    const name = new TextEncoder().encode(path);
    const size = blob.size;
    const local = zipRecord(0x04034b50, [[2, 20], [2, 0], [2, 0], [2, time], [2, date], [4, crc], [4, size], [4, size], [2, name.length], [2, 0]]);
    const central = zipRecord(0x02014b50, [
      [2, 20], [2, 20], [2, 0], [2, 0], [2, time], [2, date], [4, crc], [4, size], [4, size],
      [2, name.length], [2, 0], [2, 0], [2, 0], [2, 0], [4, 0], [4, offset],
    ]);
    parts.push(local, name, blob);
    centrals.push(central, name);
    offset += local.length + name.length + size;
  }
  const centralSize = centrals.reduce((sum, part) => sum + part.length, 0);
  const end = zipRecord(0x06054b50, [[2, 0], [2, 0], [2, entries.length], [2, entries.length], [4, centralSize], [4, offset], [2, 0]]);
  return new Blob([...parts, ...centrals, end], { type: "application/zip" });
}

async function zipEntry(path, blob) {
  return { path, blob, crc: await blobCrc(blob) };
}

function outputName() {
  return presentSlots().map((slot) => GAMES[slot].name).join("-");
}

async function downloadBundle(label, keep = () => true) {
  const { extras, path, crc } = state.output;
  const entries = [];
  for (const extra of extras.filter((file) => keep(file.path))) entries.push(await zipEntry(extra.path, extra.blob));
  if (keep(path)) entries.push({ path, blob: await outputFile(), crc });
  download(storedZip(entries), `${outputName()}-${label}.zip`);
}

function downloadExtra(suffix, name) {
  const blob = findExtra(suffix);
  if (blob) download(blob, name);
}

async function isoFiles(iso) {
  const volume = new DataView(await iso.slice(16 * SECTOR, 17 * SECTOR).arrayBuffer());
  const start = volume.getUint32(158, true) * SECTOR;
  const directory = new Uint8Array(await iso.slice(start, start + volume.getUint32(166, true)).arrayBuffer());
  const view = new DataView(directory.buffer);
  const files = new Map();
  let at = 0;
  while (at < directory.length) {
    const length = directory[at];
    if (!length) {
      at = (Math.floor(at / SECTOR) + 1) * SECTOR;
      continue;
    }
    const name = new TextDecoder().decode(directory.subarray(at + 33, at + 33 + directory[at + 32])).replace(/;1$/, "");
    const from = view.getUint32(at + 2, true) * SECTOR;
    files.set(name, iso.slice(from, from + view.getUint32(at + 10, true)));
    at += length;
  }
  return files;
}

async function downloadUsb() {
  const files = await isoFiles(await outputFile());
  const parts = [...files.keys()].filter((name) => /^UNDERTALE\.P(AK|K\d)$/.test(name)).sort();
  const pak = new Blob(parts.map((name) => files.get(name)));
  const entries = [await zipEntry("undertale/UNDERTALE.ELF", files.get(PS2_BOOT_FILE)), await zipEntry("undertale/undertale.pak", pak)];
  download(storedZip(entries), `${outputName()}-PS2-USB.zip`);
}

function setUpDropZone(slot) {
  const { drop } = fields[slot];
  const highlight = (on) => (event) => {
    event.preventDefault();
    drop.toggleAttribute("data-over", on);
  };
  drop.addEventListener("dragenter", highlight(true));
  drop.addEventListener("dragover", highlight(true));
  drop.addEventListener("dragleave", highlight(false));
  drop.addEventListener("drop", (event) => {
    highlight(false)(event);
    const entries = entriesFromDrop(event.dataTransfer.items);
    queueImport(slot, () => filesFromDrop(entries, (count) => showImportProgress(0, `Reading folder: ${count} files found`), showUnpacking));
  });
}

async function removeGame(slot) {
  if (!confirm(`Remove ${GAMES[slot].name}'s files from this browser? Your saves on the console are not affected.`)) return;
  await clearGame(slot);
  state.games = Object.fromEntries(Object.entries(state.games).filter(([name]) => name !== slot));
  fields[slot].replacing = false;
  state.output = null;
  if (presentSlots().length === 0) theme.sleep();
  else theme.wake(state.games);
  renderGame();
  renderConsole();
}

function setUpField(slot) {
  const field = fields[slot];
  setUpDropZone(slot);

  field.pickFolder.addEventListener("change", (event) => {
    const files = filesFromInput(event.target.files);
    event.target.value = "";
    if (files.length > 0) queueImport(slot, async () => files);
  });

  field.pickZip.addEventListener("change", (event) => {
    const zip = event.target.files[0];
    event.target.value = "";
    if (zip && isZip(zip)) queueImport(slot, () => filesFromZip(zip, showUnpacking));
  });

  field.replaceGame.addEventListener("click", () => {
    field.replacing = true;
    renderGame();
  });

  field.removeGame.addEventListener("click", () => removeGame(slot));
}

function setUpDownloads() {
  const onClick = (button, action) => button.addEventListener("click", action);

  onClick(ui.downloadPspZip, () => downloadBundle("PSP"));
  onClick(ui.downloadPspEboot, () => downloadExtra("EBOOT.PBP", "EBOOT.PBP"));
  onClick(ui.downloadVitaVpk, () => downloadExtra(".vpk", `${outputName()}.vpk`));
  onClick(ui.downloadVitaData, () => downloadBundle("Vita-data", (path) => path.startsWith("data/")));
  onClick(ui.download3dsZip, () => downloadBundle("3DS"));
  onClick(ui.download3dsApp, () => downloadExtra(".3dsx", "undertale.3dsx"));
  onClick(ui.download3dsCia, () => downloadExtra(".cia", "undertale.cia"));
  onClick(ui.downloadWiiZip, () => downloadBundle("Wii"));
  onClick(ui.downloadWiiuZip, () => downloadBundle("WiiU"));
  onClick(ui.downloadPs2Iso, async () => download(await outputFile(), `${outputName()}.iso`));
  onClick(ui.downloadPs2Usb, downloadUsb);
  onClick(ui.downloadPs3Pkg, async () => download(await outputFile(), `${outputName()}.pkg`));
  onClick(ui.downloadXbox360Zip, () => downloadBundle("Xbox360"));
}

function setUpControls() {
  for (const input of consoleInputs) {
    input.addEventListener("change", () => {
      if (!input.checked) return;
      state.target = input.value;
      saveConsole(state.target);
      renderConsole();
    });
  }

  ui.build.addEventListener("click", startBuild);

  window.addEventListener("beforeunload", (event) => {
    if (state.building) event.preventDefault();
  });
}

async function restoreGames() {
  const games = {};
  for (const slot of SLOTS) {
    const saved = await loadGame(slot);
    if (saved) games[slot] = saved;
  }
  return games;
}

async function start() {
  const saved = readSavedConsole();
  if (saved && CONSOLES[saved]) state.target = saved;
  SLOTS.forEach(setUpField);
  setUpDownloads();
  setUpControls();
  renderConsole();
  state.games = await restoreGames();
  renderGame();
  if (presentSlots().length > 0) theme.wake(state.games).then(() => theme.greet(false));
}

start();
