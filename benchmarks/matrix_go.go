package main

import "fmt"

func main() {
	a := make([]int32, 128*128)
	b := make([]int32, 128*128)
	c := make([]int32, 128*128)

	for i := 0; i < 128; i++ {
		for j := 0; j < 128; j++ {
			a[i*128+j] = int32(i + j)
			b[i*128+j] = int32(i - j)
		}
	}

	for i := 0; i < 128; i++ {
		for j := 0; j < 128; j++ {
			for k := 0; k < 128; k++ {
				c[i*128+j] += a[i*128+k] * b[k*128+j]
			}
		}
	}

	fmt.Println(c[0])
	fmt.Println(c[8191])
}
