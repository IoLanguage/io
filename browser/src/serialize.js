// Binary serialization across the bridge buffer.
// Values by reference (JS objects, promises, Io objects) go through the VM's
// handle table and proxy factory, so both directions take the VM.

export const TYPE_NIL        = 0;
export const TYPE_TRUE       = 1;
export const TYPE_FALSE      = 2;
export const TYPE_NUMBER     = 3;
export const TYPE_STRING     = 4;
export const TYPE_ARRAY      = 5;
export const TYPE_OBJECT     = 6;
export const TYPE_JSREF      = 7;
export const TYPE_IOREF      = 8;
export const TYPE_ERROR      = 9;
export const TYPE_UNDEFINED  = 10;
export const TYPE_TYPEDARRAY = 11;
export const TYPE_FUTURE     = 12;
export const TYPE_BIGINT     = 13;

// TypedArray itemType byte mapping (must match C side)
const TYPED_ARRAY_CTORS = [
	Uint8Array,    // 0
	Uint16Array,   // 1
	Uint32Array,   // 2
	Int8Array,     // 3
	Int16Array,    // 4
	Int32Array,    // 5
	Float32Array,  // 6
	Float64Array,  // 7
];

const TYPED_ARRAY_MAP = new Map();
TYPED_ARRAY_CTORS.forEach((ctor, i) => TYPED_ARRAY_MAP.set(ctor, i));

const encoder = new TextEncoder();
const decoder = new TextDecoder();

// The JS proxies that stand for Io objects, and which VM and handle each is
// for. A proxy answers any property name with a function, so this is the
// only way to tell one from an ordinary JS object.
const ioProxies = new WeakMap();

export function noteIoProxy(proxy, vm, handle) {
	ioProxies.set(proxy, { vm, handle });
}

// { vm, handle } if value is a proxy for an Io object, else undefined.
export function ioProxyInfo(value) {
	return (typeof value === "function") ? ioProxies.get(value) : undefined;
}

// The JS Promises that stand for Io Futures which have not settled yet, and
// which VM and Io object each is for. Handed back to Io, such a Promise
// arrives as that object. Once it settles it is an ordinary Promise.
const ioPromises = new WeakMap();

export function noteIoPromise(promise, vm, handle) {
	ioPromises.set(promise, { vm, handle });
}

export function forgetIoPromise(promise) {
	ioPromises.delete(promise);
}

// Bytes on their way to the VM. Values are written here first and copied
// into the bridge buffer in one piece, so a value can be any size: the VM
// is asked for a buffer that fits once the size is known.
export class Writer {
	constructor() {
		this.bytes = new Uint8Array(256);
		this.view = new DataView(this.bytes.buffer);
		this.length = 0;
		this.handles = [];   // JS handles registered for what was written
	}

	reset() {
		this.length = 0;
		this.handles.length = 0;
		// Don't hold on to a buffer that one large value left big
		if (this.bytes.length > 1024 * 1024) {
			this.bytes = new Uint8Array(256);
			this.view = new DataView(this.bytes.buffer);
		}
		return this;
	}

	// Make room for n more bytes; returns where they go
	grow(n) {
		const at = this.length;
		const need = at + n;
		if (need > this.bytes.length) {
			const bigger = new Uint8Array(Math.max(need, this.bytes.length * 2));
			bigger.set(this.bytes.subarray(0, at));
			this.bytes = bigger;
			this.view = new DataView(bigger.buffer);
		}
		this.length = need;
		return at;
	}

	// grow() first, on its own line: it can replace this.bytes and this.view
	u8(v) { const at = this.grow(1); this.bytes[at] = v; }
	u32(v) { const at = this.grow(4); this.view.setUint32(at, v, true); }
	i32(v) { const at = this.grow(4); this.view.setInt32(at, v, true); }
	f64(v) { const at = this.grow(8); this.view.setFloat64(at, v, true); }
	raw(bytes) { const at = this.grow(bytes.length); this.bytes.set(bytes, at); }

	// [length:u32][UTF-8 bytes]
	text(str) {
		if (str.length > 4096) {
			// Long: encode to its exact size first
			const encoded = encoder.encode(str);
			this.u32(encoded.length);
			return this.raw(encoded);
		}
		// Short: encode in place. A character takes at most 3 bytes per
		// UTF-16 unit.
		const at = this.grow(4 + str.length * 3);
		const { written } = encoder.encodeInto(str, this.bytes.subarray(at + 4));
		this.view.setUint32(at, written, true);
		this.length = at + 4 + written;
	}
}

function write(vm, w, val, visited) {
	if (val === null) return w.u8(TYPE_NIL);
	if (val === undefined) return w.u8(TYPE_UNDEFINED);
	if (val === true) return w.u8(TYPE_TRUE);
	if (val === false) return w.u8(TYPE_FALSE);

	if (typeof val === "number") {
		w.u8(TYPE_NUMBER);
		return w.f64(val);
	}

	if (typeof val === "string") {
		w.u8(TYPE_STRING);
		return w.text(val);
	}

	// BigInt → TYPE_BIGINT (decimal string wire format)
	if (typeof val === "bigint") {
		w.u8(TYPE_BIGINT);
		return w.text(val.toString());
	}

	if (typeof val === "symbol") {
		throw new Error("bridge error: JS Symbol cannot cross the bridge");
	}

	// A proxy for an Io object goes back as that object. One from another
	// VM means nothing to this one, and goes as an opaque JS object.
	const proxy = ioProxyInfo(val);
	if (proxy) {
		if (proxy.vm === vm) {
			w.u8(TYPE_IOREF);
			return w.i32(proxy.handle);
		}
		w.u8(TYPE_JSREF);
		return w.i32(register(vm, w, val));
	}

	// TypedArray → TYPE_TYPEDARRAY
	if (ArrayBuffer.isView(val) && !(val instanceof DataView)) {
		const itemType = TYPED_ARRAY_MAP.get(val.constructor);
		if (itemType !== undefined) {
			w.u8(TYPE_TYPEDARRAY);
			w.u8(itemType);
			w.u32(val.length);
			return w.raw(new Uint8Array(val.buffer, val.byteOffset, val.byteLength));
		}
	}

	// Containers: Array, Map, Set — deep copy with cycle detection
	if (Array.isArray(val) || val instanceof Set) {
		visited = enter(visited, val);
		const items = Array.isArray(val) ? val : Array.from(val);
		w.u8(TYPE_ARRAY);
		w.u32(items.length);
		for (let i = 0; i < items.length; i++) write(vm, w, items[i], visited);
		visited.delete(val);
		return;
	}

	if (val instanceof Map) {
		visited = enter(visited, val);
		w.u8(TYPE_OBJECT);
		w.u32(val.size);
		for (const [k, v] of val) {
			w.text(String(k));
			write(vm, w, v, visited);
		}
		visited.delete(val);
		return;
	}

	// The Promise for an Io Future that has not settled goes back as the Io
	// object it was made for
	const made = ioPromises.get(val);
	if (made && made.vm === vm) {
		w.u8(TYPE_IOREF);
		return w.i32(made.handle);
	}

	// Promise/thenable → TYPE_FUTURE (pass Promise by handle, C side creates IoFuture)
	// All other objects pass by reference JS→Io
	w.u8(typeof val.then === "function" ? TYPE_FUTURE : TYPE_JSREF);
	w.i32(register(vm, w, val));
}

function enter(visited, val) {
	if (!visited) visited = new Set();
	if (visited.has(val)) {
		throw new Error("bridge error: cyclic structure cannot be serialized");
	}
	visited.add(val);
	return visited;
}

function register(vm, w, val) {
	const h = vm.handles.register(val);
	w.handles.push(h);
	return h;
}

// Write values one after another into a Writer (take it from vm.writer()
// and give it back with vm.recycle()). If one of them can't be written,
// nothing is: the handles the others were given are released.
export function encode(vm, w, values) {
	try {
		for (let i = 0; i < values.length; i++) write(vm, w, values[i], null);
	} catch (e) {
		for (const h of w.handles) vm.handles.release(h);
		w.handles.length = 0;
		throw e;
	}
	return w;
}

export function deserialize(vm, buf, offset) {
	const type = buf[offset];
	offset++;

	switch (type) {
	case TYPE_NIL:
		return { value: null, offset };

	case TYPE_TRUE:
		return { value: true, offset };

	case TYPE_FALSE:
		return { value: false, offset };

	case TYPE_NUMBER: {
		const view = new DataView(buf.buffer, buf.byteOffset);
		return { value: view.getFloat64(offset, true), offset: offset + 8 };
	}

	case TYPE_STRING: {
		const view = new DataView(buf.buffer, buf.byteOffset);
		const len = view.getUint32(offset, true);
		offset += 4;
		const str = decoder.decode(buf.subarray(offset, offset + len));
		return { value: str, offset: offset + len };
	}

	case TYPE_ARRAY: {
		const view = new DataView(buf.buffer, buf.byteOffset);
		const count = view.getUint32(offset, true);
		offset += 4;
		const arr = [];
		for (let i = 0; i < count; i++) {
			const r = deserialize(vm, buf, offset);
			arr.push(r.value);
			offset = r.offset;
		}
		return { value: arr, offset };
	}

	case TYPE_OBJECT: {
		const view = new DataView(buf.buffer, buf.byteOffset);
		const count = view.getUint32(offset, true);
		offset += 4;
		const map = new Map();
		for (let i = 0; i < count; i++) {
			const klen = view.getUint32(offset, true);
			offset += 4;
			const key = decoder.decode(buf.subarray(offset, offset + klen));
			offset += klen;
			const r = deserialize(vm, buf, offset);
			map.set(key, r.value);
			offset = r.offset;
		}
		return { value: map, offset };
	}

	case TYPE_JSREF: {
		const view = new DataView(buf.buffer, buf.byteOffset);
		return { value: vm.handles.get(view.getInt32(offset, true)), offset: offset + 4 };
	}

	case TYPE_IOREF: {
		const view = new DataView(buf.buffer, buf.byteOffset);
		return { value: vm.proxy(view.getInt32(offset, true)), offset: offset + 4 };
	}

	case TYPE_UNDEFINED:
		return { value: undefined, offset };

	case TYPE_TYPEDARRAY: {
		const itemType = buf[offset];
		offset++;
		const view = new DataView(buf.buffer, buf.byteOffset);
		const count = view.getUint32(offset, true);
		offset += 4;
		const Ctor = TYPED_ARRAY_CTORS[itemType] || Uint8Array;
		const byteLen = count * Ctor.BYTES_PER_ELEMENT;
		// Copy bytes out and create typed array
		const copy = new Uint8Array(byteLen);
		copy.set(buf.subarray(offset, offset + byteLen));
		return { value: new Ctor(copy.buffer, 0, count), offset: offset + byteLen };
	}

	case TYPE_BIGINT: {
		const view = new DataView(buf.buffer, buf.byteOffset);
		const len = view.getUint32(offset, true);
		offset += 4;
		const str = decoder.decode(buf.subarray(offset, offset + len));
		return { value: BigInt(str), offset: offset + len };
	}

	case TYPE_ERROR: {
		// { error: { message, handle } }: the caller makes the Error
		const view = new DataView(buf.buffer, buf.byteOffset);
		const len = view.getUint32(offset, true);
		offset += 4;
		const message = decoder.decode(buf.subarray(offset, offset + len));
		offset += len;
		let handle = 0;
		if (offset + 4 <= buf.length) {
			handle = view.getInt32(offset, true);
			offset += 4;
		}
		return { value: null, error: { message, handle }, offset };
	}

	default:
		return { value: null, offset };
	}
}
