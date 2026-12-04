package main

import "fmt"

func main() {
	var checksum int32
	for round := int32(0); round < 10000; round++ {
		batch := make([][]int32, 0, 64)
		for i := int32(0); i < 64; i++ {
			batch = append(batch, []int32{round, i, 1, 2, 3, 4, 5, 6})
		}
		for _, values := range batch {
			for _, value := range values {
				checksum += value
			}
		}
	}
	fmt.Println(checksum)
}
