package main

import "fmt"

func main() {
	var sum int64

	for i := int64(1); i < 10000000; i++ {
		sum += (i * 7919) / 17
		sum += (i * 3571) % 997
	}

	fmt.Println(sum)
}
