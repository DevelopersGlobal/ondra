fn main() {
    let mut count = 0i64;
    for n in 2i64..5000000 {
        let (mut prime, mut d) = (true, 2i64);
        while d * d <= n { if n % d == 0 { prime = false; break } d += 1; }
        if prime { count += 1 }
    }
    println!("{count}");
}
