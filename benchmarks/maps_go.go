package main

import "fmt"

func work(round int64, n int64) int64 {
	m := make(map[int64]int64)
	var total int64
	for i := int64(0); i < n; i++ {
		m[i] = i*3 + round
	}
	for i := int64(0); i < n; i++ {
		if v, ok := m[i]; ok {
			total += v
		}
	}
	for i := int64(0); i < n; i++ {
		if i%2 == 0 {
			delete(m, i)
		}
	}
	for i := int64(0); i < n; i++ {
		if i%2 == 1 {
			m[i] = i*5 + round
		}
	}
	for i := int64(0); i < n; i++ {
		if v, ok := m[i]; ok {
			total += v
		}
	}
	return total
}

func main() {
	var total int64
	for round := int64(0); round < 10; round++ {
		total += work(round, 500000)
	}
	fmt.Println(total)
}
