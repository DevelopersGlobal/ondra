// node tests/web_print.mjs prog.wasm expected.txt: calls the exported `show` and checks what it printed.
import { readFileSync } from "node:fs";
import { loadOndra } from "../web/ondra.js";

const lines = [];
const game = await loadOndra(readFileSync(process.argv[2]), line => lines.push(line));
game.call("show");
const got = lines.join("\n") + "\n";
const want = readFileSync(process.argv[3], "utf8");
if (got !== want) {
  console.error(`browser build printed:\n${got}wanted:\n${want}`);
  process.exit(1);
}
console.log("ok: browser build prints the same as the native one");
