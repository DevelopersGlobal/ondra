package main

import "fmt"

func sort(x []int, lo, hi int) {
	if lo >= hi {
		return
	}
	p, i, j := x[(lo+hi)/2], lo, hi
	for i <= j {
		for x[i] < p {
			i++
		}
		for x[j] > p {
			j--
		}
		if i <= j {
			x[i], x[j] = x[j], x[i]
			i++
			j--
		}
	}
	sort(x, lo, j)
	sort(x, i, hi)
}
func main() {
	n := 20000000
	p := []int{}
	for i := 0; i <= n; i++ {
		v := 0
		if i > 1 {
			v = 1
		}
		p = append(p, v)
	}
	for i := 2; i*i <= n; i++ {
		if p[i] == 1 {
			for j := i * i; j <= n; j += i {
				p[j] = 0
			}
		}
	}
	c := 0
	for _, v := range p {
		c += v
	}
	fmt.Println(c)
	x := []int{}
	s := 42
	for i := 0; i < 5000000; i++ {
		s = (s*1103515245 + 12345) % 2147483648
		x = append(x, s)
	}
	sort(x, 0, len(x)-1)
	fmt.Println(x[0])
	fmt.Println(x[2500000])
	b := []byte{}
	for i := 0; i < 3000000; i++ {
		b = append(b, "ab"...)
	}
	fmt.Println(len(b))
}
