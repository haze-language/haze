package main

import "fmt"

func main() {
	values := make([]int32, 100000)

	for i := range values {
		values[i] = int32((i*7919 + 104729) % 100003)
	}

	for i := range values {
		for j := 0; j < len(values)-i-1; j++ {
			if values[j] > values[j+1] {
				values[j], values[j+1] = values[j+1], values[j]
			}
		}
	}

	fmt.Println(values[0])
	fmt.Println(values[len(values)-1])
}
