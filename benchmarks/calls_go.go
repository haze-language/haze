package main

func square(x int64) int64 {
	return x * x
}

func main() {
	var sum int64
	for i := int64(0); i < 10000000; i++ {
		sum += square(i)
	}
	_ = sum
}
