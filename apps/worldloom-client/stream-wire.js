// Shared framing, handshake and delivery receipts for the player stream.
export const WLST_MAGIC = 0x574c5354; // "WLST"
export const WLST_VERSION = 1;

export const FrameType = Object.freeze({
  SERVER_HELLO: 0x01,
  PARTITION_FULL_BATCH: 0x02,
  PARTITION_CELL_PATCH: 0x03,
  PARTITION_UNLOAD_BATCH: 0x04,
  ENTITY_DELTA_BATCH: 0x05,
  WORLD_EVENT_BATCH: 0x06,
  SERVER_POSE_SNAPSHOT: 0x07,

  CLIENT_HELLO_SUBSCRIBE: 0x81,
  CLIENT_INPUT_CMD: 0x82,
  CLIENT_SPATIAL_ACTION: 0x83,
  CLIENT_CONTAINER_ACTION: 0x84,
  CLIENT_DELIVERY_ACK: 0x85,
});

// ---------------------------------------------------------------------------
// Spec26CRC32 (IEEE 802.3 polynomial 0xEDB88320)
// ---------------------------------------------------------------------------

const CRC32_TABLE = new Uint32Array(256);
for (let i = 0; i < 256; i++) {
  let c = i >>> 0;
  for (let j = 0; j < 8; j++) {
    c = (c & 1) ? ((c >>> 1) ^ 0xedb88320) >>> 0 : (c >>> 1);
  }
  CRC32_TABLE[i] = c >>> 0;
}

export function spec26Crc32(bytes, offset = 0, length = bytes.length - offset) {
  let crc = 0xffffffff;
  const end = offset + length;
  for (let i = offset; i < end; i++) {
    crc = (CRC32_TABLE[(crc ^ bytes[i]) & 0xff] ^ (crc >>> 8)) >>> 0;
  }
  return (crc ^ 0xffffffff) >>> 0;
}

// ---------------------------------------------------------------------------
// ZigZag & LEB128 Varint Helpers (32-bit and lossless BigInt 64-bit)
// ---------------------------------------------------------------------------

export function encodeZigZag32(n) {
  const i = n | 0;
  return (((i << 1) ^ (i >> 31)) >>> 0);
}

export function decodeZigZag32(u) {
  const v = u >>> 0;
  return ((v >>> 1) ^ -(v & 1)) | 0;
}

const U64_MASK = 0xffffffffffffffffn;

function exactInteger(value) {
  if (typeof value === "number" && !Number.isSafeInteger(value))
    throw new RangeError("64-bit values outside the safe integer range require BigInt or decimal text");
  return BigInt(value);
}

export function encodeZigZag64(n) {
  const bi = BigInt.asIntN(64, exactInteger(n));
  const zz = ((bi << 1n) ^ (bi >> 63n)) & U64_MASK;
  return zz;
}

export function decodeZigZag64(u) {
  const bu = BigInt.asUintN(64, BigInt(u));
  const sign = -(bu & 1n);
  return BigInt.asIntN(64, (bu >> 1n) ^ sign);
}

export function bigIntToSafeNumber(value) {
  const integer = exactInteger(value);
  const n = Number(integer);
  return Number.isSafeInteger(n) ? n : integer.toString();
}

const textEncoder = new TextEncoder();
const textDecoder = new TextDecoder("utf-8", { fatal: false });

export class ByteWriter {
  constructor(initialCap = 256) {
    this.buf = new Uint8Array(initialCap);
    this.view = new DataView(this.buf.buffer);
    this.len = 0;
  }

  ensure(extra) {
    if (this.len + extra <= this.buf.length) return;
    let next = this.buf.length * 2;
    while (next < this.len + extra) next *= 2;
    const grown = new Uint8Array(next);
    grown.set(this.buf.subarray(0, this.len), 0);
    this.buf = grown;
    this.view = new DataView(this.buf.buffer);
  }

  putU8(v) {
    this.ensure(1);
    this.buf[this.len++] = v & 0xff;
  }

  putU16(v) {
    this.ensure(2);
    this.view.setUint16(this.len, v & 0xffff, true);
    this.len += 2;
  }

  putU32(v) {
    this.ensure(4);
    this.view.setUint32(this.len, v >>> 0, true);
    this.len += 4;
  }

  putU64(v) {
    this.ensure(8);
    const bi = BigInt.asUintN(64, BigInt(v));
    this.view.setBigUint64(this.len, bi, true);
    this.len += 8;
  }

  putF32(v) {
    if (!Number.isFinite(v)) throw new Error("non-finite f32");
    this.ensure(4);
    this.view.setFloat32(this.len, v, true);
    this.len += 4;
  }

  putF64(v) {
    if (!Number.isFinite(v)) throw new Error("non-finite f64");
    this.ensure(8);
    this.view.setFloat64(this.len, v, true);
    this.len += 8;
  }

  putVarU32(v) {
    let u = v >>> 0;
    this.ensure(5);
    while (u >= 0x80) {
      this.buf[this.len++] = (u & 0x7f) | 0x80;
      u >>>= 7;
    }
    this.buf[this.len++] = u & 0x7f;
  }

  putVarI32(v) {
    this.putVarU32(encodeZigZag32(v));
  }

  putVarU64(v) {
    let bi = BigInt.asUintN(64, exactInteger(v));
    this.ensure(10);
    while (bi >= 0x80n) {
      this.buf[this.len++] = Number((bi & 0x7fn) | 0x80n);
      bi >>= 7n;
    }
    this.buf[this.len++] = Number(bi & 0x7fn);
  }

  putVarI64(v) {
    this.putVarU64(encodeZigZag64(v));
  }

  putBytes(arr) {
    const u8 = arr instanceof Uint8Array ? arr : new Uint8Array(arr);
    this.putVarU32(u8.length);
    this.ensure(u8.length);
    this.buf.set(u8, this.len);
    this.len += u8.length;
  }

  putStr(s) {
    const encoded = textEncoder.encode(String(s ?? ""));
    this.putBytes(encoded);
  }

  toUint8Array() {
    return this.buf.slice(0, this.len);
  }
}

export class ByteReader {
  constructor(bytes, start = 0, end = bytes.length) {
    this.bytes = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    this.view = new DataView(this.bytes.buffer, this.bytes.byteOffset, this.bytes.byteLength);
    this.pos = start;
    this.end = end;
  }

  remaining() {
    return this.end - this.pos;
  }

  readU8() {
    if (this.pos + 1 > this.end) throw new Error("unexpected EOF (u8)");
    return this.bytes[this.pos++];
  }

  readU16() {
    if (this.pos + 2 > this.end) throw new Error("unexpected EOF (u16)");
    const v = this.view.getUint16(this.pos, true);
    this.pos += 2;
    return v;
  }

  readU32() {
    if (this.pos + 4 > this.end) throw new Error("unexpected EOF (u32)");
    const v = this.view.getUint32(this.pos, true);
    this.pos += 4;
    return v;
  }

  readF32() {
    if (this.pos + 4 > this.end) throw new Error("unexpected EOF (f32)");
    const v = this.view.getFloat32(this.pos, true);
    this.pos += 4;
    if (!Number.isFinite(v)) throw new Error("non-finite f32");
    return v;
  }

  readF64() {
    if (this.pos + 8 > this.end) throw new Error("unexpected EOF (f64)");
    const v = this.view.getFloat64(this.pos, true);
    this.pos += 8;
    if (!Number.isFinite(v)) throw new Error("non-finite f64");
    return v;
  }

  readVarU32() {
    let val = 0;
    for (let i = 0; i < 5; i++) {
      if (this.pos >= this.end) throw new Error("truncated varu32");
      const b = this.bytes[this.pos++];
      if (i === 4 && b > 0x0f) throw new Error("varu32 overflow");
      val = (val | ((b & 0x7f) << (i * 7))) >>> 0;
      if ((b & 0x80) === 0) return val;
    }
    throw new Error("varu32 too long");
  }

  readVarI32() {
    return decodeZigZag32(this.readVarU32());
  }

  readVarU64() {
    let val = 0n;
    for (let i = 0; i < 10; i++) {
      if (this.pos >= this.end) throw new Error("truncated varu64");
      const b = this.bytes[this.pos++];
      if (i === 9 && b > 0x01) throw new Error("varu64 overflow");
      val |= BigInt(b & 0x7f) << BigInt(i * 7);
      if ((b & 0x80) === 0) return val;
    }
    throw new Error("varu64 too long");
  }

  readVarI64() {
    return decodeZigZag64(this.readVarU64());
  }

  readBytes() {
    const len = this.readVarU32();
    if (this.pos + len > this.end) throw new Error("truncated byte slice");
    const out = this.bytes.subarray(this.pos, this.pos + len);
    this.pos += len;
    return out;
  }

  readStr() {
    return textDecoder.decode(this.readBytes());
  }
}

// ---------------------------------------------------------------------------
// WLST Envelope Framing Helpers
// ---------------------------------------------------------------------------

export function beginWlstFrame(frameType, cap = 128) {
  const w = new ByteWriter(cap);
  w.putU32(WLST_MAGIC);
  w.putU8(WLST_VERSION);
  w.putU8(frameType);
  return w;
}

export function finishWlstFrame(w) {
  const crc = spec26Crc32(w.buf, 0, w.len);
  w.putU32(crc);
  return w.toUint8Array();
}

export function unwrapWlstFrame(buffer) {
  const u8 = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
  if (u8.length < 10) throw new Error("WLST frame too short");
  const payloadEnd = u8.length - 4;
  const view = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
  const expectedCrc = view.getUint32(payloadEnd, true);
  if (spec26Crc32(u8, 0, payloadEnd) !== expectedCrc) {
    throw new Error("WLST CRC32 mismatch");
  }
  const magic = view.getUint32(0, true);
  if (magic !== WLST_MAGIC) throw new Error("WLST invalid magic");
  const version = u8[4];
  if (version !== WLST_VERSION) throw new Error(`WLST unsupported version: ${version}`);
  const frameType = u8[5];
  return {
    frameType,
    reader: new ByteReader(u8, 6, payloadEnd),
  };
}

// ---------------------------------------------------------------------------
// Server -> Client Frame Encoders & Decoders (0x01..0x07)
// ---------------------------------------------------------------------------

export function encodeServerHello(msg) {
  const w = beginWlstFrame(FrameType.SERVER_HELLO, 96);
  w.putU8(msg.is3d ? 1 : 0);
  w.putU16(msg.partitionSx ?? 16);
  w.putU16(msg.partitionSy ?? 16);
  w.putU16(msg.partitionSz ?? 16);
  w.putU16(msg.tickHz ?? 60);
  w.putVarU64(msg.participantEntityId ?? 0);
  w.putVarU64(msg.worldRevision ?? 0);
  w.putVarI64(msg.worldTime ?? 0);
  w.putU8(msg.viewMode ?? 0);
  w.putStr(msg.worldId ?? "");
  w.putStr(msg.branchId ?? "");
  return finishWlstFrame(w);
}

export function decodeServerHello(r) {
  const d3 = r.readU8();
  if (d3 > 1) throw new Error("SERVER_HELLO invalid is_3d");
  const out = {
    type: FrameType.SERVER_HELLO,
    is3d: d3 !== 0,
    partitionSx: r.readU16(),
    partitionSy: r.readU16(),
    partitionSz: r.readU16(),
    tickHz: r.readU16(),
    participantEntityId: bigIntToSafeNumber(r.readVarU64()),
    worldRevision: bigIntToSafeNumber(r.readVarU64()),
    worldTime: bigIntToSafeNumber(r.readVarI64()),
    viewMode: r.readU8(),
    worldId: r.readStr(),
    branchId: r.readStr(),
  };
  if (r.remaining() !== 0) throw new Error("SERVER_HELLO trailing bytes");
  return out;
}

// ---------------------------------------------------------------------------
// Client -> Server Frame Encoders & Decoders (0x81..0x85)
// ---------------------------------------------------------------------------

export function encodeClientHelloSubscribe(msg) {
  const w = beginWlstFrame(FrameType.CLIENT_HELLO_SUBSCRIBE, 96);
  w.putStr(msg.participantName ?? "");
  w.putU16(msg.viewRadiusXz ?? 2);
  w.putU16(msg.viewRadiusY ?? 2);
  w.putU32(msg.capabilityFlags ?? 0);
  w.putStr(msg.requestedWorldId ?? "");
  w.putStr(msg.requestedBranchId ?? "main");
  return finishWlstFrame(w);
}

export function decodeClientHelloSubscribe(r) {
  const out = {
    type: FrameType.CLIENT_HELLO_SUBSCRIBE,
    participantName: r.readStr(),
    viewRadiusXz: r.readU16(),
    viewRadiusY: r.readU16(),
    capabilityFlags: r.readU32(),
    requestedWorldId: r.readStr(),
    requestedBranchId: r.readStr(),
  };
  if (r.remaining() !== 0) throw new Error("CLIENT_HELLO_SUBSCRIBE trailing bytes");
  return out;
}

export function encodeClientDeliveryAck(ack) {
  const w = beginWlstFrame(FrameType.CLIENT_DELIVERY_ACK, 96);
  w.putU8((ack.ackStage ?? 0) & 0xff);
  w.putU8((ack.mediaChannel ?? 0) & 0xff);
  w.putVarU64(ack.ackPosition ?? 0);
  w.putVarU64(ack.networkSeq ?? 0);
  w.putVarU64(ack.stateRevision ?? 0);
  w.putStr(ack.subscriptionId ?? "");
  w.putStr(ack.deliveryId ?? "");
  return finishWlstFrame(w);
}

export function decodeClientDeliveryAck(r) {
  const ackStage = r.readU8();
  if (ackStage > 2) throw new Error("CLIENT_DELIVERY_ACK invalid stage");
  const out = {
    type: FrameType.CLIENT_DELIVERY_ACK,
    ackStage,
    mediaChannel: r.readU8(),
    ackPosition: bigIntToSafeNumber(r.readVarU64()),
    networkSeq: bigIntToSafeNumber(r.readVarU64()),
    stateRevision: bigIntToSafeNumber(r.readVarU64()),
    subscriptionId: r.readStr(),
    deliveryId: r.readStr(),
  };
  if (r.remaining() !== 0) throw new Error("CLIENT_DELIVERY_ACK trailing bytes");
  return out;
}
