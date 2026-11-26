function extractTheme(module, games) {
  const worker = new Worker(new URL("./worker.js", import.meta.url), { type: "module" });

  return new Promise((resolve, reject) => {
    worker.onmessage = ({ data }) => {
      if (data.type === "line") return;
      worker.terminate();
      if (data.type === "done" && data.code === 0) resolve(new Map(data.files.map((file) => [file.path, file.blob])));
      else reject(new Error(data.message ?? "the builder couldn't read the artwork"));
    };
    worker.onerror = (event) => {
      worker.terminate();
      reject(new Error(event.message || "the worker stopped"));
    };
    worker.postMessage({ theme: true, module, games });
  });
}

function openWorld(name, entry, files) {
  const blobOf = (path, type) => new Blob([files.get(path)], { type });

  return {
    name,

    async image(key) {
      const info = entry.images[key];
      if (!info) return null;
      const blob = blobOf(info.file, "image/png");
      const bitmap = await createImageBitmap(blob);
      const url = URL.createObjectURL(blob);
      return { url, bitmap, width: bitmap.width, height: bitmap.height, frameWidth: info.w, frameHeight: info.h, frames: info.frames };
    },

    async sound(key) {
      if (key === "music") return entry.music ? blobOf(entry.music, "audio/ogg") : null;
      return entry.sounds[key] ? files.get(entry.sounds[key]) : null;
    },

    async font() {
      return entry.font ? files.get(entry.font).arrayBuffer() : null;
    },

    line(key) {
      const text = entry.lines[key];
      return text ? [{ text, color: null }] : null;
    },
  };
}

export async function openGameAssets(module, games) {
  const files = await extractTheme(module, games);
  const manifest = JSON.parse(await files.get("theme.json").text());
  return Object.fromEntries(Object.entries(manifest).map(([name, entry]) => [name, openWorld(name, entry, files)]));
}
