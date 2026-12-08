package main

import (
	"fmt"
	"os"
	"runtime"
	"time"
)

func main() {
	fmt.Println("hello from Go", runtime.Version(), "on", runtime.GOOS, runtime.GOARCH)
	ch := make(chan int)
	for i := 0; i < 4; i++ {
		go func(n int) { ch <- n * n }(i)
	}
	sum := 0
	for i := 0; i < 4; i++ {
		sum += <-ch
	}
	fmt.Println("goroutines say:", sum)
	time.Sleep(50 * time.Millisecond)
	host, _ := os.Hostname()
	fmt.Println("hostname:", host, "cpus:", runtime.NumCPU())
}
