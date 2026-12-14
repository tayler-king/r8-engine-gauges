#!/usr/bin/env node
import { createHash } from "node:crypto";
import {
  closeSync,
  fstatSync,
  openSync,
  readSync,
  writeFileSync,
} from "node:fs";
import { pathToFileURL } from "node:url";

const maximumImageBytes = 64 * 1024 * 1024;
const maximumEntries = 4096;
const maximumOutputBytes = 65536;
const maximumFileBytes = 1048576;

function requireValid(condition, message) {
  if (!condition) {
    throw new Error(message);
  }
}

function pointer(bytes, offset) {
  return {
    unit: bytes.readUInt16LE(offset),
    index: bytes.readUInt16LE(offset + 2),
  };
}

export class FlashFs3 {
  constructor(bytes) {
    requireValid(
      bytes.length >= 4096 && bytes.length <= maximumImageBytes,
      "Image size exceeds supported bounds",
    );
    requireValid(
      bytes.readUInt16LE(0) === 16 && bytes[2] === 76,
      "Expected little-endian FlashFS3 unit info",
    );
    this.bytes = bytes;
    const unitPower = bytes.readUInt16LE(4);
    requireValid(
      unitPower >= 12 && unitPower <= 24,
      "Unsupported flash unit size",
    );
    this.unitBytes = 2 ** unitPower;
    requireValid(bytes.length % this.unitBytes === 0, "Partial flash unit");
    this.unitCount = bytes.length / this.unitBytes;
    const bootPointer = pointer(bytes, 12);
    requireValid(
      bootPointer.unit === 1 && bootPointer.index === 2,
      "Unsupported boot location",
    );
    const candidates = [];
    for (let alignmentPower = 0; alignmentPower <= 12; alignmentPower++) {
      try {
        const boot = this.physicalExtent(0, 2, alignmentPower).data;
        if (
          boot.length === 24 &&
          boot.readUInt16LE(0) === 24 &&
          boot[2] === 3 &&
          boot[3] === 0 &&
          boot.subarray(4, 12).equals(Buffer.from("QSSL_F3S")) &&
          boot.readUInt16LE(18) === alignmentPower
        ) {
          candidates.push({ alignmentPower, boot });
        }
      } catch {}
    }
    requireValid(
      candidates.length === 1,
      "Cannot identify an unambiguous FlashFS3 boot record",
    );
    const { alignmentPower, boot } = candidates[0];
    this.alignmentPower = alignmentPower;
    requireValid(
      boot.readUInt16LE(12) === 0 && boot.readUInt16LE(14) === this.unitCount,
      "Boot geometry mismatch",
    );
    this.root = pointer(boot, 20);
    this.units = new Map();
    for (let physical = 0; physical < this.unitCount; physical++) {
      const info = bytes.subarray(
        physical * this.unitBytes,
        physical * this.unitBytes + 16,
      );
      if (info.every((value) => value === 255)) {
        continue;
      }
      requireValid(
        info.readUInt16LE(0) === 16 &&
          info[2] === 76 &&
          info.readUInt16LE(4) === unitPower,
        `Unit ${physical} has incompatible geometry`,
      );
      const logicalHeaderStart = (physical + 1) * this.unitBytes - 64;
      if (
        bytes
          .subarray(logicalHeaderStart, logicalHeaderStart + 32)
          .every((value) => value === 255)
      )
        continue;
      const logical = this.physicalExtent(physical, 1, alignmentPower).data;
      requireValid(
        logical.length >= 24 && logical.readUInt16LE(0) === logical.length,
        "Invalid logical unit record",
      );
      const number = logical.readUInt16LE(2);
      requireValid(
        number > 0 && number <= this.unitCount && !this.units.has(number),
        "Duplicate or invalid logical unit",
      );
      this.units.set(number, physical);
    }
  }

  physicalExtent(physical, index, alignmentPower) {
    requireValid(
      Number.isInteger(index) && index >= 0 && index < this.unitBytes / 32,
      "Extent index out of bounds",
    );
    const unitStart = physical * this.unitBytes;
    const headerStart = unitStart + this.unitBytes - (index + 1) * 32;
    const header = this.bytes.subarray(headerStart, headerStart + 32);
    const status = header.readUInt32LE(0);
    requireValid(
      header.readUInt32LE(4) === status && header.readUInt32LE(8) === status,
      "Uncommitted extent status",
    );
    requireValid(
      (status & 0x71) === 0x30 && (status & 0x0c) === 0x0c,
      "Unsupported free, deleted, split or superseded extent",
    );
    const offset =
      (header[19] * 65536 + header.readUInt16LE(20)) * 2 ** alignmentPower;
    const length = header.readUInt16LE(22);
    requireValid(
      offset + length <= headerStart - unitStart,
      "Extent data overlaps headers or leaves its unit",
    );
    return {
      data: this.bytes.subarray(
        unitStart + offset,
        unitStart + offset + length,
      ),
      next: status & 2 ? null : pointer(header, 24),
      type: status & 0x300,
    };
  }

  extent(reference) {
    requireValid(this.units.has(reference.unit), "Unknown logical unit");
    return this.physicalExtent(
      this.units.get(reference.unit),
      reference.index,
      this.alignmentPower,
    );
  }

  entry(reference) {
    const extent = this.extent(reference);
    requireValid(
      extent.type === 0x200 && extent.data.length >= 28,
      "Invalid directory extent",
    );
    const data = extent.data;
    const nameLength = data[3];
    const statOffset = 8 + ((nameLength + 3) & ~3);
    requireValid(
      data.readUInt16LE(0) === 8 &&
        nameLength > 0 &&
        statOffset + 20 === data.length &&
        data[8 + nameLength - 1] === 0 &&
        data.readUInt16LE(statOffset) === 20,
      "Unsupported directory entry layout",
    );
    const name = data.subarray(8, 8 + nameLength - 1).toString("utf8");
    requireValid(
      !/[\x00-\x1f\x7f]/.test(name) && !name.includes("\ufffd"),
      "Invalid entry name",
    );
    return {
      name,
      mode: data.readUInt16LE(statOffset + 2),
      first: pointer(data, 4),
      next: extent.next,
    };
  }

  children(directory) {
    requireValid((directory.mode & 0xf000) === 0x4000, "Not a directory");
    const visited = new Set();
    const entries = [];
    let reference = directory.first;
    if (reference.unit === 65535 && reference.index === 65535) {
      return entries;
    }
    while (reference) {
      const key = `${reference.unit}:${reference.index}`;
      requireValid(
        !visited.has(key) && visited.size < maximumEntries,
        "Directory cycle or entry limit",
      );
      visited.add(key);
      const entry = this.entry(reference);
      requireValid(
        entry.name !== "." && entry.name !== ".." && !entry.name.includes("/"),
        "Unsafe child name",
      );
      requireValid(
        !entries.some((existing) => existing.name === entry.name),
        "Duplicate child name",
      );
      entries.push(entry);
      reference = entry.next;
    }
    return entries;
  }

  readFile(path) {
    const entry = this.lookup(path);
    requireValid((entry.mode & 0xf000) === 0x8000, "Not a regular file");
    const visited = new Set();
    const chunks = [];
    let length = 0;
    let reference = entry.first;
    if (reference.unit === 65535 && reference.index === 65535)
      return Buffer.alloc(0);
    while (reference) {
      const key = `${reference.unit}:${reference.index}`;
      requireValid(
        !visited.has(key) && visited.size < maximumEntries,
        "File cycle or extent limit",
      );
      visited.add(key);
      const extent = this.extent(reference);
      requireValid(extent.type === 0x300, "Unsupported file extent type");
      length += extent.data.length;
      requireValid(
        length <= maximumFileBytes,
        "File exceeds 1 MiB extraction limit",
      );
      chunks.push(extent.data);
      reference = extent.next;
    }
    return Buffer.concat(chunks, length);
  }

  lookup(path) {
    requireValid(
      path.startsWith("/") && path.length <= 1024,
      "Expected bounded absolute image path",
    );
    const components = path.split("/").filter(Boolean);
    requireValid(
      components.length <= 32 &&
        components.every((name) => name !== "." && name !== ".."),
      "Invalid path components",
    );
    let current = this.entry(this.root);
    for (const component of components) {
      const entry = this.children(current).find(
        (candidate) => candidate.name === component,
      );
      requireValid(entry, `Image path not found: ${path}`);
      current = entry;
    }
    return current;
  }
}

function main() {
  const [source, path = "/", destination] = process.argv.slice(2);
  requireValid(
    source && process.argv.length <= 5,
    "Usage: read_flashfs3.mjs IMAGE [DIRECTORY | FILE NEW_OUTPUT]",
  );
  const descriptor = openSync(source, "r");
  let bytes;
  try {
    const metadata = fstatSync(descriptor);
    requireValid(
      metadata.isFile() &&
        metadata.size >= 4096 &&
        metadata.size <= maximumImageBytes,
      "Unsupported image file size",
    );
    bytes = Buffer.alloc(metadata.size);
    let offset = 0;
    while (offset < bytes.length) {
      const count = readSync(
        descriptor,
        bytes,
        offset,
        bytes.length - offset,
        offset,
      );
      requireValid(count > 0, "Truncated image");
      offset += count;
    }
  } finally {
    closeSync(descriptor);
  }
  const image = new FlashFs3(bytes);
  if (destination) {
    const content = image.readFile(path);
    writeFileSync(destination, content, { flag: "wx", mode: 0o600 });
    console.log(
      JSON.stringify({
        path,
        bytes: content.length,
        sha256: createHash("sha256").update(content).digest("hex"),
      }),
    );
    return;
  }
  const entries = image
    .children(image.lookup(path))
    .map(({ name, mode }) => ({ name, mode: mode.toString(8) }));
  const output = JSON.stringify(
    {
      unitBytes: image.unitBytes,
      units: image.unitCount,
      alignment: 2 ** image.alignmentPower,
      path,
      entries,
    },
    null,
    2,
  );
  requireValid(
    Buffer.byteLength(output) < maximumOutputBytes,
    "Listing output exceeds 64 KiB",
  );
  console.log(output);
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? "").href) {
  try {
    main();
  } catch (error) {
    console.error(error.message);
    process.exitCode = 1;
  }
}
