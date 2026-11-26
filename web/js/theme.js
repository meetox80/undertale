import { openGameAssets } from "./assets.js";
import { MessageBox } from "./message.js";
import { Sounds } from "./sound.js";
import { Sprite, Ticker, prefersStill } from "./sprite.js";

const WORLD_PREF = "undertale-world";
const SCALE = 2;
const WALK = { speed: 180, step: 220 };
const DASH = { speed: 360, step: 120, gap: 96 };
const LEAD_X = 40;
const KONAMI = ["ArrowUp", "ArrowUp", "ArrowDown", "ArrowDown", "ArrowLeft", "ArrowRight", "ArrowLeft", "ArrowRight", "b", "a"];
const IDLE_MS = 90000;

const SOUND = { cursor: "move", ok: "select", cancel: "hurt", save: "save", done: "done" };

const PEOPLE = {
  undertale: {
    flowey: { label: "Flowey", art: "flowey", face: "flowey", voice: "flowey", beat: 500 },
    toriel: { label: "Toriel", art: "toriel", face: "toriel", voice: "toriel" },
    papyrus: { label: "Papyrus", art: "papyrusbody", face: "papyrus", voice: "papyrus" },
    sans: { label: "Sans", art: "sans", face: "sansface", voice: "sans" },
    dog: { label: "Annoying Dog", art: "dog", face: "dog", bark: "bark", beat: 300 },
  },
  deltarune: {
    ralsei: { label: "Ralsei", art: "ralsei", face: "ralseiface", voice: "ralsei" },
    susie: { label: "Susie", art: "susie", face: "susieface", voice: "susie" },
  },
};

const NARRATORS = {
  undertale: { voice: "narrator" },
  deltarune: { voice: null },
};

const TALKS = {
  undertale: {
    imported: [
      ["flowey", "welcome"],
      ["flowey", "flowey2"],
    ],
    welcome: [[null, "saved"]],
    done: [["toriel", "done"]],
    failed: [[null, "failed"]],
    race: [["dog", "dog"]],
    determined: [[null, "determined"]],
  },
  deltarune: {
    imported: [
      ["ralsei", "welcome"],
      ["susie", "susie"],
    ],
    welcome: [[null, "saved"]],
    done: [["ralsei", "done"]],
    failed: [["ralsei", "failed"]],
    race: [["susie", "build"]],
    determined: [[null, "saved"]],
  },
};

const CLICKS = {
  undertale: {
    flowey: [[["flowey", "welcome"]], [["flowey", "flowey2"]], [["flowey", "flowey3"]]],
    toriel: [[["toriel", "toriel2"]], [["toriel", "toriel3"]]],
    papyrus: [[["papyrus", "papyrus3"]], [["papyrus", "papyrus2"]], [["papyrus", "build"]]],
    sans: [[["sans", "sans"]], [["sans", "sans2"]], [["sans", "sans3"]]],
    dog: [[["dog", "dog"]]],
  },
  deltarune: {
    ralsei: [[["ralsei", "welcome"]], [["ralsei", "ralsei2"]], [["ralsei", "ralsei3"]]],
    susie: [[["susie", "susie"]], [["susie", "susie2"]], [["susie", "susie3"]]],
  },
};

const WORDS = {
  undertale: { hello: "imported", dog: "race", flowey: "flowey", toriel: "toriel", papyrus: "papyrus", sans: "sans", determination: "determined" },
  deltarune: { hello: "imported", kris: "race", ralsei: "ralsei", susie: "susie" },
};

const RUNNERS = {
  undertale: ["walk", "dog"],
  deltarune: ["walkralsei", "walksusie", "walk"],
};

const BALLOONS = {
  undertale: { surprise: { art: "exclaim", scale: 1 }, love: { art: "heart", scale: 2 } },
  deltarune: { surprise: { art: "exclaim", scale: 2 }, love: { art: "heart", scale: 2 } },
};

const ART = ["logo", "heart", "exclaim", "savepoint", "dogsleep"];

function isTyping(target) {
  return target instanceof HTMLElement && (target.isContentEditable || /^(INPUT|TEXTAREA|SELECT)$/.test(target.tagName));
}

function cropUrl(image, scale = 1) {
  const canvas = document.createElement("canvas");
  canvas.width = image.frameWidth * scale;
  canvas.height = image.frameHeight * scale;
  const context = canvas.getContext("2d");
  context.imageSmoothingEnabled = false;
  context.drawImage(image.bitmap, 0, 0, image.frameWidth, image.frameHeight, 0, 0, canvas.width, canvas.height);
  return canvas.toDataURL();
}

function spriteOf(image, scale = SCALE, className = "") {
  return new Sprite(image, { width: image.frameWidth, height: image.frameHeight, scale, className });
}

export class Theme {
  constructor(builder) {
    this.builder = builder;
    this.awake = null;
    this.games = null;
    this.assets = null;
    this.generation = 0;
    this.keys = [];
    this.letters = "";
    this.runners = new Map();
    this.hero = document.getElementById("hero");
    this.toggles = document.getElementById("toggles");
    this.soundToggle = document.getElementById("toggle-sound");
    this.musicToggle = document.getElementById("toggle-music");

    this.soundToggle.addEventListener("click", () => {
      const sounds = this.awake?.sounds;
      if (!sounds) return;
      sounds.setEnabled(!sounds.enabled);
      this.renderToggles();
    });
    this.musicToggle.addEventListener("click", () => {
      const sounds = this.awake?.sounds;
      if (!sounds) return;
      sounds.setMusic(!sounds.musicOn);
      this.renderToggles();
    });
    document.addEventListener("pointerover", (event) => this.hoverButton(event));
    document.addEventListener("focusin", (event) => this.focusButton(event));
    document.addEventListener("click", (event) => this.clickButton(event), true);
    window.addEventListener("keydown", (event) => this.secretKeys(event));
    for (const name of ["pointermove", "pointerdown", "keydown", "scroll", "wheel"]) {
      window.addEventListener(name, () => this.poke(), { passive: true });
    }
  }

  wake(games, world) {
    if (this.games !== games) {
      this.assets = null;
      this.games = games;
    }
    const generation = ++this.generation;
    return this.load(games, world)
      .then((awake) => {
        if (generation !== this.generation) {
          awake.release();
          return;
        }
        this.teardown();
        this.awake = awake;
        this.show();
      })
      .catch((error) => console.warn("The page couldn't borrow the game's look:", error));
  }

  async load(games, wanted) {
    this.assets ??= this.builder
      .compile()
      .then((module) => openGameAssets(module, games))
      .catch((error) => {
        this.assets = null;
        throw error;
      });
    const worlds = await this.assets;
    const names = Object.keys(worlds);
    const name = [wanted, this.savedWorld(), ...names].find((candidate) => names.includes(candidate));
    const world = worlds[name];

    const keys = [...ART, ...RUNNERS[name], ...Object.values(PEOPLE[name]).flatMap((person) => [person.art, person.face])];
    const art = Object.fromEntries(await Promise.all([...new Set(keys)].map(async (key) => [key, await world.image(key)])));
    const logos = Object.fromEntries(
      await Promise.all(names.filter((other) => other !== name).map(async (other) => [other, await worlds[other].image("logo")])),
    );

    const fontData = await world.font();
    const font = fontData ? new FontFace(`Game ${name}`, fontData) : null;
    await font?.load();

    const sounds = new Sounds(world);
    sounds.preload([...Object.values(SOUND), ...Object.values(PEOPLE[name]).flatMap((person) => [person.voice, person.bark])]);
    const ticker = new Ticker();
    const box = new MessageBox({
      onConfirm: () => sounds.play(SOUND.ok, { volume: 0.35 }),
      onType: (voice) => sounds.play(voice, { volume: 0.25 }),
    });

    return {
      name,
      world,
      worlds,
      art,
      logos,
      font,
      sounds,
      ticker,
      box,
      clicks: {},
      balloons: new Map(),
      people: new Map(),
      release() {
        ticker.clear();
        box.release();
        sounds.release();
        if (font) document.fonts.delete(font);
        for (const image of [...Object.values(art), ...Object.values(logos)]) if (image) URL.revokeObjectURL(image.url);
      },
    };
  }

  savedWorld() {
    try {
      return localStorage.getItem(WORLD_PREF);
    } catch {
      return null;
    }
  }

  switchWorld(name) {
    try {
      localStorage.setItem(WORLD_PREF, name);
    } catch {}
    this.awake?.sounds.play(SOUND.save, { volume: 0.5 });
    const apply = () => this.wake(this.games, name);
    if (prefersStill()) {
      apply();
      return;
    }
    const curtain = document.createElement("div");
    curtain.className = "pointer-events-none fixed inset-0 z-90 bg-black opacity-0";
    document.body.append(curtain);
    curtain
      .animate([{ opacity: 0 }, { opacity: 1 }], { duration: 200, fill: "forwards" })
      .finished.then(apply)
      .then(() => curtain.animate([{ opacity: 1 }, { opacity: 0 }], { duration: 600, fill: "forwards" }).finished)
      .finally(() => curtain.remove());
  }

  sleep() {
    this.generation++;
    this.games = null;
    this.assets = null;
    this.teardown();
  }

  teardown() {
    const awake = this.awake;
    if (!awake) return;
    this.awake = null;
    clearTimeout(awake.idleTimer);
    awake.release();
    const root = document.documentElement;
    root.classList.remove("awake");
    delete root.dataset.world;
    for (const name of ["--heart", "--savepoint", "--game-font"]) root.style.removeProperty(name);
    this.hero.replaceChildren();
    this.hero.hidden = true;
    this.toggles.hidden = true;
    for (const runner of this.runners.values()) runner.el.remove();
    this.runners.clear();
    document.querySelector('link[rel="icon"]')?.setAttribute("href", "data:,");
  }

  show() {
    const awake = this.awake;
    const root = document.documentElement;
    if (awake.font) {
      document.fonts.add(awake.font);
      root.style.setProperty("--game-font", `"Game ${awake.name}"`);
    }
    if (awake.art.heart) {
      const heart = cropUrl(awake.art.heart, 2);
      root.style.setProperty("--heart", `url(${heart})`);
      document.querySelector('link[rel="icon"]')?.setAttribute("href", heart);
    }
    if (awake.art.savepoint) root.style.setProperty("--savepoint", `url(${cropUrl(awake.art.savepoint, 2)})`);
    root.dataset.world = awake.name;
    root.classList.add("awake");

    this.buildHero();
    this.renderToggles();
    awake.sounds.setTrack("music");
    this.poke();
  }

  buildHero() {
    const awake = this.awake;
    const logos = document.createElement("div");
    logos.className = "mb-5 flex flex-wrap items-center justify-center gap-x-8 gap-y-4";

    const logo = document.createElement("img");
    logo.src = awake.art.logo.url;
    logo.alt = awake.name === "undertale" ? "Undertale" : "Deltarune";
    logo.className = "max-w-full pixelated";
    logo.style.width = `${awake.art.logo.frameWidth * SCALE}px`;
    logos.append(logo);

    for (const [other, image] of Object.entries(awake.logos)) {
      if (!image) continue;
      const button = document.createElement("button");
      button.type = "button";
      button.className = "hero-other cursor-pointer bg-transparent p-1.5 opacity-40 mix-blend-screen hover:opacity-100 focus-visible:opacity-100 focus-visible:outline-2 focus-visible:outline-offset-4 focus-visible:outline-frame";
      button.setAttribute("aria-label", `Dress the page as ${other === "undertale" ? "Undertale" : "Deltarune"}`);
      const picture = document.createElement("img");
      picture.src = image.url;
      picture.alt = "";
      picture.className = "block max-w-full pixelated";
      picture.style.width = `${image.frameWidth}px`;
      button.append(picture);
      button.addEventListener("click", () => this.switchWorld(other));
      logos.append(button);
    }

    const cast = document.createElement("div");
    cast.className = "flex items-end justify-center gap-6 tiny:gap-2.5 tiny:[zoom:0.75]";
    for (const [who, person] of Object.entries(PEOPLE[awake.name])) {
      const image = awake.art[person.art];
      if (!image) continue;
      const button = document.createElement("button");
      button.type = "button";
      button.className = "hero-who relative block cursor-pointer bg-transparent p-0 focus-visible:outline-2 focus-visible:outline-offset-4 focus-visible:outline-frame";
      button.setAttribute("aria-label", person.label);
      const sprite = spriteOf(image);
      button.append(sprite.el);
      button.addEventListener("click", () => this.clickPerson(who));
      cast.append(button);
      awake.people.set(who, { button, sprite, image });
      if (person.beat && !prefersStill()) {
        awake.ticker.add((time) => {
          if (this.awake !== awake) return false;
          if (!awake.sleeping || who !== "dog") sprite.frame(Math.floor(time / person.beat) % image.frames, 0);
          return true;
        });
      }
    }

    this.hero.replaceChildren(logos, cast);
    this.hero.hidden = false;
  }

  balloon(who, kind) {
    const awake = this.awake;
    const person = awake?.people.get(who);
    const spec = awake && BALLOONS[awake.name][kind];
    const image = spec && awake.art[spec.art];
    if (!person || !image) return;
    awake.balloons.get(who)?.remove();
    const sprite = spriteOf(image, spec.scale, "pointer-events-none absolute bottom-[calc(100%+4px)] left-1/2 -translate-x-1/2");
    person.button.append(sprite.el);
    awake.balloons.set(who, sprite.el);
    setTimeout(() => sprite.el.remove(), 1500);
  }

  renderToggles() {
    const sounds = this.awake?.sounds;
    this.toggles.hidden = !sounds?.available;
    if (!sounds) return;
    this.soundToggle.textContent = sounds.enabled ? "sound on" : "sound off";
    this.soundToggle.setAttribute("aria-pressed", String(sounds.enabled));
    this.musicToggle.hidden = !sounds.canPlayMusic();
    this.musicToggle.textContent = sounds.musicOn ? "music on" : "music off";
    this.musicToggle.setAttribute("aria-pressed", String(sounds.musicOn));
  }

  face(who) {
    const awake = this.awake;
    const image = who && awake.art[PEOPLE[awake.name][who].face];
    return image ? cropUrl(image) : null;
  }

  async talk(name) {
    const awake = this.awake;
    if (!awake || awake.box.open) return;
    const lines = typeof name === "string" ? TALKS[awake.name][name] : name;
    if (!lines) return;
    const prepared = [];
    for (const [who, key] of lines) {
      const segments = awake.world.line(key);
      if (!segments) continue;
      const person = who ? PEOPLE[awake.name][who] : NARRATORS[awake.name];
      prepared.push({ segments, bust: this.face(who), side: "left", voice: person.voice ?? null });
    }
    const bark = lines.map(([who]) => who && PEOPLE[awake.name][who].bark).find(Boolean);
    if (bark) awake.sounds.play(bark, { volume: 0.4 });
    if (prepared.length) await awake.box.conversation(prepared);
  }

  clickPerson(who) {
    const awake = this.awake;
    if (!awake || awake.box.open) return;
    this.balloon(who, "surprise");
    const options = CLICKS[awake.name][who];
    const count = awake.clicks[who] ?? 0;
    awake.clicks[who] = count + 1;
    this.talk(options[count % options.length]);
  }

  poke() {
    const awake = this.awake;
    if (!awake) return;
    if (awake.sleeping) this.wakeUp();
    clearTimeout(awake.idleTimer);
    awake.idleTimer = setTimeout(() => this.doze(), IDLE_MS);
  }

  doze() {
    const awake = this.awake;
    const image = awake?.art.dogsleep;
    if (!image || awake.box.open) return;
    awake.sleeping = true;
    const sprite = spriteOf(image, SCALE, "absolute right-0 bottom-0");
    this.hero.append(sprite.el);
    awake.sleeper = sprite.el;
    if (prefersStill()) return;
    awake.ticker.add((time) => {
      if (this.awake !== awake || !awake.sleeping) return false;
      sprite.frame(Math.floor(time / 900) % image.frames, 0);
      return true;
    });
  }

  wakeUp() {
    const awake = this.awake;
    awake.sleeping = false;
    awake.sleeper?.remove();
    awake.sleeper = null;
  }

  secretKeys(event) {
    const awake = this.awake;
    if (!awake || awake.box.open || isTyping(event.target) || event.ctrlKey || event.metaKey || event.altKey) return;
    const key = event.key.length === 1 ? event.key.toLowerCase() : event.key;
    this.keys = [...this.keys, key].slice(-KONAMI.length);
    if (this.keys.join(",") === KONAMI.join(",")) {
      this.keys = [];
      this.race();
      return;
    }
    if (key.length !== 1) return;
    this.letters = (this.letters + key).slice(-16);
    for (const [word, action] of Object.entries(WORDS[awake.name])) {
      if (!this.letters.endsWith(word)) continue;
      this.letters = "";
      awake.sounds.play(SOUND.save, { volume: 0.4 });
      if (action === "race") this.race();
      else if (CLICKS[awake.name][action]) this.clickPerson(action);
      else this.talk(action);
      return;
    }
  }

  runnerSprites(parent) {
    const awake = this.awake;
    return RUNNERS[awake.name]
      .filter((key) => awake.art[key])
      .map((key) => {
        const image = awake.art[key];
        const sprite = spriteOf(image, SCALE, key === "dog" ? "-scale-x-100" : "");
        parent.append(sprite.el);
        return { sprite, image };
      });
  }

  race() {
    const awake = this.awake;
    if (!awake || awake.racing || prefersStill()) return;
    awake.racing = true;
    const lane = document.createElement("div");
    lane.className = "pointer-events-none fixed bottom-2 left-0 z-110 flex items-end gap-3";
    lane.setAttribute("aria-hidden", "true");
    const sprites = this.runnerSprites(lane);
    document.body.append(lane);
    this.talk("race");
    const distance = window.innerWidth + lane.scrollWidth;
    const duration = distance * 3.2;
    let start = null;
    awake.ticker.add((time) => {
      start ??= time;
      const elapsed = time - start;
      for (const { sprite, image } of sprites) sprite.frame(Math.floor(elapsed / DASH.step) % image.frames, 0);
      lane.style.transform = `translateX(${(elapsed / duration) * distance - lane.scrollWidth}px)`;
      if (elapsed < duration && this.awake === awake) return true;
      lane.remove();
      awake.racing = false;
      return false;
    });
  }

  greet(fresh) {
    this.talk(fresh ? "imported" : "welcome");
  }

  celebrate() {
    const awake = this.awake;
    if (!awake) return;
    awake.sounds.play(SOUND.done, { volume: 0.5 });
    for (const who of awake.people.keys()) this.balloon(who, "love");
    setTimeout(() => this.talk("done"), 700);
  }

  warn() {
    const awake = this.awake;
    if (!awake) return;
    awake.sounds.play(SOUND.cancel, { volume: 0.5 });
    for (const who of awake.people.keys()) this.balloon(who, "surprise");
    this.talk("failed");
  }

  progress(status, fraction, running) {
    const awake = this.awake;
    if (!awake) return;
    let runner = this.runners.get(status);
    if (!runner) {
      const el = document.createElement("div");
      el.className = "runner pointer-events-none absolute bottom-[calc(100%-96px)] left-0 flex items-end gap-1";
      el.setAttribute("aria-hidden", "true");
      status.prepend(el);
      runner = { el, sprites: this.runnerSprites(el), goal: 0, running: false, active: false, x: null, last: null, moved: -Infinity, dash: false };
      this.runners.set(status, runner);
    }
    runner.goal = Math.min(1, Math.max(0, fraction));
    runner.running = running;
    if (runner.active) return;
    runner.active = true;
    awake.ticker.add((time) => this.walk(status, runner, time));
  }

  walk(status, runner, time) {
    const width = status.clientWidth;
    const goal = Math.min(Math.max(0, width - runner.el.offsetWidth), Math.max(0, runner.goal * width - LEAD_X));
    const elapsed = runner.last === null ? 0 : Math.min(100, time - runner.last);
    runner.last = time;
    if (runner.x === null || goal < runner.x - 1 || prefersStill()) {
      runner.x = goal;
    } else if (goal > runner.x) {
      runner.dash = goal - runner.x > DASH.gap;
      runner.x = Math.min(goal, runner.x + ((runner.dash ? DASH : WALK).speed * elapsed) / 1000);
      runner.moved = time;
    }
    runner.el.style.transform = `translateX(${runner.x}px)`;
    const pace = runner.dash ? DASH : WALK;
    const walking = time - runner.moved < pace.step || (runner.running && !prefersStill());
    for (const { sprite, image } of runner.sprites) sprite.frame(walking ? Math.floor(time / pace.step) % image.frames : 0, 0);
    if (runner.running || walking) return true;
    runner.active = false;
    runner.last = null;
    return false;
  }

  hoverButton(event) {
    const button = event.target.closest?.(".btn, .choice, .hero-who, .hero-other");
    if (!button || button.disabled || button.contains(event.relatedTarget)) return;
    this.awake?.sounds.play(SOUND.cursor, { volume: 0.25 });
  }

  focusButton(event) {
    const button = event.target.closest?.(".btn, .choice");
    if (!button || !event.target.matches(":focus-visible")) return;
    this.awake?.sounds.play(SOUND.cursor, { volume: 0.25 });
  }

  clickButton(event) {
    const button = event.target.closest?.(".btn, #toggles button, .choice");
    if (!button || button.disabled || button.getAttribute("aria-disabled") === "true") return;
    const sound = button.classList.contains("btn-subtle") ? SOUND.cancel : SOUND.ok;
    this.awake?.sounds.play(sound, { volume: 0.35 });
  }
}
