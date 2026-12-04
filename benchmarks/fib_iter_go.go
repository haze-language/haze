package main

func main() {
	var a, b int64 = 0, 1
	for i := 0; i < 10000000; i++ {
		t := a + b
		a = b
		b = t
	}
	_ = a
}
