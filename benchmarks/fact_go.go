package main

func factorial(n int32) int32 {
	if n <= 1 {
		return 1
	}
	return n * factorial(n-1)
}

const answer int32 = 479001600

func main() {
	println(answer)
}
