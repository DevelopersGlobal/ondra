function sort(x, lo, hi) {
  if (lo >= hi) return;
  const p = x[(lo + hi) >> 1];
  let i = lo, j = hi;
  while (i <= j) {
    while (x[i] < p) i++;
    while (x[j] > p) j--;
    if (i <= j) { const t = x[i]; x[i++] = x[j]; x[j--] = t; }
  }
  sort(x, lo, j);
  sort(x, i, hi);
}
const n = 20000000, p = [];
for (let i = 0; i <= n; i++) p.push(i > 1 ? 1 : 0);
for (let i = 2; i * i <= n; i++) if (p[i]) for (let j = i * i; j <= n; j += i) p[j] = 0;
let c = 0;
for (const v of p) c += v;
console.log(c);
const x = [];
// Doubles cannot hold the full product, so split it to get the same numbers.
let s = 42;
const M = 2147483648, A = 1103515245, hiA = Math.floor(A / 65536), loA = A % 65536;
for (let i = 0; i < 5000000; i++) { s = (((s * hiA) % M) * 65536 + s * loA + 12345) % M; x.push(s); }
sort(x, 0, x.length - 1);
console.log(x[0]);
console.log(x[2500000]);
let b = "";
for (let i = 0; i < 3000000; i++) b += "ab";
console.log(b.length);
