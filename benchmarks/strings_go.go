package main

func main() {
	result := ""
	for range 100000 {
		result += "hello"
	}
	print(len(result))
}
