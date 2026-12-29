// node tests/web.mjs memory.wasm mul.wasm division.wasm: the browser build must act like the native one.
import { readFileSync } from "node:fs";
import { loadOndra } from "../web/ondra.js";
const [, , memory, mul, division] = process.argv;
const lines = [];
(await loadOndra(readFileSync(memory), l => lines.push(l))).call("main");
const want = readFileSync(new URL("memory.expected", import.meta.url), "utf8").trimEnd();
if (lines.join("\n") !== want) throw new Error("memory.ondra prints something else:\n" + lines.join("\n"));

lines.length = 0;
(await loadOndra(readFileSync(division), l => lines.push(l))).call("main");
const divisionWant = readFileSync(new URL("division.expected", import.meta.url), "utf8").trimEnd();
if (lines.join("\n") !== divisionWant) throw new Error("division.ondra prints something else:\n" + lines.join("\n"));

const { instance } = await WebAssembly.instantiate(readFileSync(mul), {
  env: { dprintf() { throw new Error("overflow"); }, fflush: () => 0, exit() {} },
});
const max = 2n ** 63n - 1n, edge = [0n, 1n, -1n, 2n, -2n, 3n, 46341n, 2n ** 31n - 1n, 2n ** 31n, -(2n ** 31n),
  -(2n ** 31n) - 1n, 2n ** 32n, 3037000499n, 3037000500n, -3037000500n, max, max / 2n, max / 2n + 1n, -max, -max - 1n];
for (const a of edge) for (const b of edge) {
  const fits = a * b <= max && a * b >= -max - 1n;
  let got;
  try { got = instance.exports.ondra_mul(a, b); } catch { got = "overflow"; }
  if (got !== (fits ? a * b : "overflow")) throw new Error(`${a} * ${b} gave ${got}`);
}
console.log("web ok");
