function readBoxes(view, start, end) {
  const boxes = [];
  let at = start;

  while (at + 8 <= end) {
    let size = view.getUint32(at);
    let header = 8;
    const type = String.fromCharCode(...new Uint8Array(view.buffer, at + 4, 4));

    if (size === 1) {
      size = Number(view.getBigUint64(at + 8));
      header = 16;
    } else if (size === 0) {
      size = end - at;
    }
    if (size < header || at + size > end) break;

    boxes.push({ type, start: at + header, end: at + size });
    at += size;
  }

  return boxes;
}

function findBox(view, box, ...path) {
  let current = box;
  for (const type of path) {
    if (!current) return null;
    current = readBoxes(view, current.start, current.end).find((child) => child.type === type);
  }
  return current ?? null;
}

function readTable(view, box, rowSize, readRow) {
  const count = view.getUint32(box.start + 4);
  return Array.from({ length: count }, (_, row) => readRow(box.start + 8 + row * rowSize));
}

function expandRuns(runs) {
  return runs.flatMap(([count, value]) => Array(count).fill(value));
}

function readSampleSizes(view, stbl) {
  const stsz = findBox(view, stbl, "stsz");
  const sharedSize = view.getUint32(stsz.start + 4);
  const count = view.getUint32(stsz.start + 8);
  return Array.from({ length: count }, (_, i) => sharedSize || view.getUint32(stsz.start + 12 + i * 4));
}

function readSampleOffsets(view, stbl, sizes) {
  const co64 = findBox(view, stbl, "co64");
  const chunkOffsets = co64
    ? readTable(view, co64, 8, (at) => Number(view.getBigUint64(at)))
    : readTable(view, findBox(view, stbl, "stco"), 4, (at) => view.getUint32(at));
  const chunkRuns = readTable(view, findBox(view, stbl, "stsc"), 12, (at) => ({
    firstChunk: view.getUint32(at),
    samplesPerChunk: view.getUint32(at + 4),
  }));

  const offsets = [];
  let run = 0;
  for (let chunk = 0; chunk < chunkOffsets.length && offsets.length < sizes.length; chunk++) {
    while (run + 1 < chunkRuns.length && chunkRuns[run + 1].firstChunk <= chunk + 1) run++;

    let at = chunkOffsets[chunk];
    for (let i = 0; i < chunkRuns[run].samplesPerChunk && offsets.length < sizes.length; i++) {
      offsets.push(at);
      at += sizes[offsets.length - 1];
    }
  }
  return offsets;
}

function greatestCommonDivisor(a, b) {
  return b ? greatestCommonDivisor(b, a % b) : a;
}

function mostCommon(values) {
  const counts = new Map();
  for (const value of values) counts.set(value, (counts.get(value) ?? 0) + 1);
  return [...counts].sort((a, b) => b[1] - a[1])[0][0];
}

function readSamples(view, stbl) {
  const durations = expandRuns(readTable(view, findBox(view, stbl, "stts"), 8, (at) => [view.getUint32(at), view.getUint32(at + 4)]));
  const ctts = findBox(view, stbl, "ctts");
  const delays = ctts ? expandRuns(readTable(view, ctts, 8, (at) => [view.getUint32(at), view.getInt32(at + 4)])) : [];
  const stss = findBox(view, stbl, "stss");
  const keyFrames = stss ? new Set(readTable(view, stss, 4, (at) => view.getUint32(at))) : null;
  const sizes = readSampleSizes(view, stbl);
  const offsets = readSampleOffsets(view, stbl, sizes);

  let decodeTime = 0;
  const samples = sizes.map((size, i) => {
    const sample = {
      offset: offsets[i],
      size,
      time: decodeTime + (delays[i] ?? 0),
      duration: durations[i],
      key: !keyFrames || keyFrames.has(i + 1),
    };
    decodeTime += durations[i];
    return sample;
  });

  const first = samples.reduce((low, sample) => Math.min(low, sample.time), Infinity);
  for (const sample of samples) sample.time -= first;

  return { samples, durations };
}

function readVideoTrack(view, mdia) {
  const stbl = findBox(view, mdia, "minf", "stbl");
  const stsd = findBox(view, stbl, "stsd");
  const entry = readBoxes(view, stsd.start + 8, stsd.end)[0];
  if (!entry || !/^avc[13]$/.test(entry.type)) throw new Error("only H.264 movies can be converted");

  const avcC = readBoxes(view, entry.start + 78, entry.end).find((box) => box.type === "avcC");
  if (!avcC) throw new Error("the movie has no H.264 configuration");
  const description = new Uint8Array(view.buffer, avcC.start, avcC.end - avcC.start).slice();
  const profile = [...description.subarray(1, 4)].map((byte) => byte.toString(16).padStart(2, "0")).join("");

  const mdhd = findBox(view, mdia, "mdhd");
  const timescale = view.getUint32(mdhd.start + (view.getUint8(mdhd.start) === 1 ? 20 : 12));
  const { samples, durations } = readSamples(view, stbl);
  const frameDuration = mostCommon(durations);
  const divisor = greatestCommonDivisor(timescale, frameDuration);

  return {
    codec: `avc1.${profile}`,
    description,
    width: view.getUint16(entry.start + 24),
    height: view.getUint16(entry.start + 26),
    rate: { num: timescale / divisor, den: frameDuration / divisor },
    timescale,
    samples,
    seconds: samples.reduce((end, sample) => Math.max(end, sample.time + sample.duration), 0) / timescale,
  };
}

export function readMovie(buffer) {
  const view = new DataView(buffer);
  const moov = readBoxes(view, 0, buffer.byteLength).find((box) => box.type === "moov");
  if (!moov) throw new Error("not an MP4 movie");

  let video = null;
  let hasAudio = false;
  for (const track of readBoxes(view, moov.start, moov.end).filter((box) => box.type === "trak")) {
    const mdia = findBox(view, track, "mdia");
    const handler = findBox(view, mdia, "hdlr");
    if (!handler) continue;
    const kind = String.fromCharCode(...new Uint8Array(buffer, handler.start + 8, 4));
    if (kind === "vide" && !video) video = readVideoTrack(view, mdia);
    if (kind === "soun") hasAudio = true;
  }

  if (!video) throw new Error("the movie has no picture");
  return { ...video, hasAudio };
}
