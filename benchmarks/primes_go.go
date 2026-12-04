package main

import "fmt"

func main() {
	count := 0
	for n := 2; n < 100000; n++ {
		prime := true
		for d := 2; d < n; d++ {
			if d*d > n {
				break
			}
			if n%d == 0 {
				prime = false
				break
			}
		}
		if prime {
			count++
		}
	}
	_ = count
	fmt.Println(count)
}
