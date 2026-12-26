fn sort(x: &mut Vec<i64>, lo: i64, hi: i64) {
    if lo >= hi { return }
    let (p, mut i, mut j) = (x[((lo + hi) / 2) as usize], lo, hi);
    while i <= j {
        while x[i as usize] < p { i += 1 }
        while x[j as usize] > p { j -= 1 }
        if i <= j { x.swap(i as usize, j as usize); i += 1; j -= 1 }
    }
    sort(x, lo, j);
    sort(x, i, hi);
}
fn main() {
    let n = 20000000usize;
    let mut p: Vec<i64> = vec![];
    for i in 0..=n { p.push((i > 1) as i64) }
    let mut i = 2;
    while i * i <= n {
        if p[i] == 1 { let mut j = i * i; while j <= n { p[j] = 0; j += i } }
        i += 1;
    }
    println!("{}", p.iter().sum::<i64>());
    let (mut x, mut s): (Vec<i64>, i64) = (vec![], 42);
    for _ in 0..5000000 { s = (s * 1103515245 + 12345) % 2147483648; x.push(s) }
    let hi = x.len() as i64 - 1;
    sort(&mut x, 0, hi);
    println!("{}\n{}", x[0], x[2500000]);
    let mut b = String::new();
    for _ in 0..3000000 { b.push_str("ab") }
    println!("{}", std::hint::black_box(&b).len());
}
