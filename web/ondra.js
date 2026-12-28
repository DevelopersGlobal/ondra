// Runs an Ondra program in the browser (or Node). Build one with:
//   ondrac build game.ondra --target wasm
//
//   const game = await loadOndra("game.wasm");
//   game.call("frame", world, 3);        // runs `@export fn frame(...)`
//   game.ints(list)                      // a live view of a list[int]
//
// ints cross as numbers; str and list values cross as handles.
export async function loadOndra(source, print = console.log) {
  let memory, top = 0, line = "";
  const utf8 = new TextDecoder(); // putchar sends UTF-8 one byte at a time
  const free = new Map(); // block size -> addresses that can be reused
  const u8 = () => new Uint8Array(memory.buffer);
  const view = () => new DataView(memory.buffer);
  const text = at => {
    const m = u8();
    return new TextDecoder().decode(m.subarray(at, m.indexOf(0, at)));
  };

  // Blocks are powers of two with their size stored 8 bytes before the data.
  function alloc(size) {
    let block = 32;
    while (block < size + 8) block *= 2;
    const old = free.get(block)?.pop();
    if (old) return old;
    const at = top + 8;
    top += block;
    const missing = top - memory.buffer.byteLength;
    if (missing > 0 && memory.grow(Math.ceil(missing / 65536)) < 0) return 0;
    view().setUint32(at - 8, block, true);
    return at;
  }
  function release(at) {
    if (!at) return;
    const block = view().getUint32(at - 8, true);
    if (!free.has(block)) free.set(block, []);
    free.get(block).push(at);
  }
  // The runtime only uses %s, %d and %lld.
  function format(fmt, args) {
    return text(fmt).replace(/%(s|d|lld)/g, (_, kind) => {
      if (kind === "lld") {
        args = (args + 7) & ~7;
        args += 8;
        return view().getBigInt64(args - 8, true);
      }
      args += 4;
      return kind === "s" ? text(view().getUint32(args - 4, true)) : view().getInt32(args - 4, true);
    });
  }
  function show(more) {
    const lines = (line + more).split("\n");
    line = lines.pop();
    lines.forEach(l => print(l));
    return 0;
  }
  // printf and puts end a character that putchar left half written.
  const write = more => show(utf8.decode() + more);
  const env = {
    realloc(at, size) {
      size = Number(size);
      const room = at ? view().getUint32(at - 8, true) - 8 : 0;
      if (at && size <= room) return at;
      const next = alloc(size);
      if (next && at) { u8().copyWithin(next, at, at + room); release(at); }
      return next;
    },
    free: release,
    memcpy(to, from, n) { u8().copyWithin(to, from, from + Number(n)); return to; },
    strcmp(a, b) {
      const m = u8();
      while (m[a] && m[a] === m[b]) { a++; b++; }
      return m[a] - m[b];
    },
    snprintf(to, _max, fmt, args) {
      const bytes = new TextEncoder().encode(format(fmt, args));
      u8().set(bytes, to);
      u8()[to + bytes.length] = 0;
      return bytes.length;
    },
    printf(fmt, args) { return write(format(fmt, args)); },
    // LLVM may shorten a simple printf to one of these.
    puts(at) { return write(text(at) + "\n"); },
    putchar(c) { return show(utf8.decode(Uint8Array.of(c), { stream: true })); },
    dprintf(_fd, fmt, args) { throw new Error(format(fmt, args).trim()); },
    fflush: () => 0,
    exit(code) { throw new Error("exit " + code); },
  };

  const bytes = typeof source === "string" ? await (await fetch(source)).arrayBuffer() : source;
  const { instance } = await WebAssembly.instantiate(bytes, { env });
  memory = instance.exports.memory;
  top = memory.buffer.byteLength;
  return {
    call(name, ...args) {
      const fn = instance.exports["ondra_" + name] ?? instance.exports[name];
      if (!fn) throw new Error(`no @export fn ${name}`);
      // Handles are 32-bit numbers and ints are 64-bit, so wrap handles: {at}.
      const out = fn(...args.map(a => (typeof a === "object" ? a.at : typeof a === "number" ? BigInt(a) : a)));
      return typeof out === "bigint" ? Number(out) : typeof out === "number" ? { at: out >>> 0 } : out;
    },
    ints(list) {
      const v = view();
      return new BigInt64Array(memory.buffer, v.getUint32(list.at + 24, true), Number(v.getBigInt64(list.at + 8, true)));
    },
    // The low 32 bits of each int, two slots apart: fast enough for pixels.
    low32(list) {
      const v = view();
      return new Uint32Array(memory.buffer, v.getUint32(list.at + 24, true), 2 * Number(v.getBigInt64(list.at + 8, true)));
    },
    item(list, i) { return { at: view().getUint32(view().getUint32(list.at + 24, true) + 8 * i, true) }; },
    text: str => text(str.at),
  };
}
