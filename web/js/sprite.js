const reducedMotion = matchMedia("(prefers-reduced-motion: reduce)");

export function prefersStill() {
  return reducedMotion.matches;
}

export class Sprite {
  constructor(sheet, { width, height, scale = 1, className = "" }) {
    this.sheet = sheet;
    this.width = width;
    this.height = height;
    this.scale = scale;
    this.el = document.createElement("div");
    this.el.className = `pixelated flex-none bg-no-repeat ${className}`.trim();
    Object.assign(this.el.style, {
      width: `${width * scale}px`,
      height: `${height * scale}px`,
      backgroundImage: `url(${sheet.url})`,
      backgroundSize: `${sheet.width * scale}px ${sheet.height * scale}px`,
    });
    this.frame(0, 0);
  }

  frame(column, row) {
    this.el.style.backgroundPosition = `${-column * this.width * this.scale}px ${-row * this.height * this.scale}px`;
  }
}

export class Ticker {
  constructor() {
    this.jobs = new Set();
    this.handle = null;
    this.step = (time) => {
      this.handle = null;
      for (const job of [...this.jobs]) {
        if (job(time) === false) this.jobs.delete(job);
      }
      if (this.jobs.size > 0) this.handle = requestAnimationFrame(this.step);
    };
  }

  add(job) {
    this.jobs.add(job);
    this.handle ??= requestAnimationFrame(this.step);
    return () => this.jobs.delete(job);
  }

  clear() {
    this.jobs.clear();
    if (this.handle) cancelAnimationFrame(this.handle);
    this.handle = null;
  }
}
