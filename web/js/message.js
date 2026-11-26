const CHARACTER_DELAY = 26;
const CONFIRM_KEYS = new Set(["Enter", " ", "z", "Z"]);
const CANCEL_KEYS = new Set(["Escape", "x", "X"]);
const BUST = "talk-bust pixelated pointer-events-none fixed bottom-14 left-[max(38px,calc(50%-296px))] z-3 size-28 object-contain narrow:left-7 narrow:h-16 narrow:w-14";

export class MessageBox {
  constructor({ onConfirm, onType } = {}) {
    this.onConfirm = onConfirm;
    this.onType = onType;
    this.layer = document.createElement("div");
    this.layer.className = "group fixed inset-0 z-100 flex items-end justify-center bg-[linear-gradient(to_top,rgb(0_0_0/0.75),rgb(0_0_0/0.4)_35%,transparent_60%)] px-4 pt-4 pb-7";
    this.layer.hidden = true;
    this.layer.innerHTML = `
      <img class="${BUST}" data-side="left" alt="" hidden>
      <img class="${BUST}" data-side="right" alt="" hidden>
      <div class="talk-box relative z-2 min-h-[168px] w-[min(640px,100%)] border-6 border-white bg-black px-6 py-5 text-[32px]/[1.15] outline-none group-has-[.talk-bust:not([hidden])]:pl-[164px] narrow:min-h-[120px] narrow:px-3.5 narrow:py-3 narrow:text-[16px]/[1.4] narrow:group-has-[.talk-bust:not([hidden])]:pl-[84px]" role="dialog" aria-modal="true" aria-live="polite" tabindex="-1">
        <p class="talk-name"></p>
        <p class="talk-text whitespace-pre-line"></p>
        <span class="talk-next absolute right-3 bottom-2.5 size-4 animate-blink heart motion-reduce:animate-none" hidden></span>
      </div>`;
    document.body.append(this.layer);
    this.box = this.layer.querySelector(".talk-box");
    this.nameEl = this.layer.querySelector(".talk-name");
    this.textEl = this.layer.querySelector(".talk-text");
    this.nextEl = this.layer.querySelector(".talk-next");
    this.busts = {
      left: this.layer.querySelector('[data-side="left"]'),
      right: this.layer.querySelector('[data-side="right"]'),
    };
    this.active = null;
    this.busy = false;
    this.chain = Promise.resolve();

    this.layer.addEventListener("pointerdown", (event) => {
      event.preventDefault();
      this.confirm();
    });
    this.onKey = (event) => {
      if (!this.active) return;
      if (CONFIRM_KEYS.has(event.key)) this.confirm();
      else if (CANCEL_KEYS.has(event.key)) this.cancel();
      else return;
      event.preventDefault();
      event.stopPropagation();
    };
    window.addEventListener("keydown", this.onKey, true);
  }

  get open() {
    return Boolean(this.active) || this.busy;
  }

  conversation(lines) {
    const run = this.chain.then(async () => {
      this.busy = true;
      const previousFocus = document.activeElement;
      try {
        for (const line of lines) {
          const result = await this.show(line);
          if (result === "cancel") break;
        }
      } finally {
        this.busy = false;
        this.layer.hidden = true;
        for (const img of Object.values(this.busts)) img.hidden = true;
        previousFocus?.focus?.({ preventScroll: true });
      }
    });
    this.chain = run.catch(() => {});
    return run;
  }

  show({ name, segments, color, bust, side, voice }) {
    return new Promise((resolve) => {
      this.layer.hidden = false;
      this.nameEl.textContent = name ?? "";
      this.nameEl.hidden = !name;
      this.textEl.style.color = color ?? "";
      const spans = segments.map((segment) => {
        const span = document.createElement("span");
        if (segment.color) span.style.color = segment.color;
        if (segment.italic) span.style.fontStyle = "italic";
        if (segment.bold) span.style.fontWeight = "700";
        return span;
      });
      this.textEl.replaceChildren(...spans);
      this.nextEl.hidden = true;
      for (const [where, img] of Object.entries(this.busts)) {
        const shown = Boolean(bust) && where === side;
        if (shown && img.src !== bust) img.src = bust;
        img.hidden = !shown;
        img.toggleAttribute("data-speaking", shown);
      }
      this.box.focus({ preventScroll: true });
      const state = { parts: segments.map((segment) => [...segment.text]), spans, part: 0, at: 0, typed: 0, voice, timer: null, typing: true, resolve };
      this.active = state;
      this.typeNext(state);
    });
  }

  typeNext(state) {
    if (state !== this.active) return;
    while (state.part < state.parts.length && state.at >= state.parts[state.part].length) {
      state.part++;
      state.at = 0;
    }
    if (state.part >= state.parts.length) {
      this.finishTyping(state);
      return;
    }
    const ch = state.parts[state.part][state.at++];
    state.spans[state.part].textContent += ch;
    if (state.typed++ % 2 === 0 && /\S/.test(ch)) this.onType?.(state.voice);
    const pause = ch === "." || ch === "!" || ch === "?" ? CHARACTER_DELAY * 3 : CHARACTER_DELAY;
    state.timer = setTimeout(() => this.typeNext(state), pause);
  }

  finishTyping(state) {
    clearTimeout(state.timer);
    state.typing = false;
    state.spans.forEach((span, i) => {
      span.textContent = state.parts[i].join("");
    });
    this.nextEl.hidden = false;
  }

  confirm() {
    const state = this.active;
    if (!state) return;
    if (state.typing) {
      this.finishTyping(state);
      return;
    }
    this.onConfirm?.();
    this.close("next");
  }

  cancel() {
    const state = this.active;
    if (!state) return;
    this.close("cancel");
  }

  close(result) {
    const state = this.active;
    clearTimeout(state.timer);
    this.active = null;
    state.resolve(result);
  }

  release() {
    if (this.active) this.close("cancel");
    window.removeEventListener("keydown", this.onKey, true);
    this.layer.remove();
  }
}
