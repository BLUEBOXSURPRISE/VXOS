package main

import (
	"fmt"
	"io"
	"net/http"
	"os"
	"strings"
	"time"
)

// fetch: get a web page with Go's own HTTP + TLS, over VXOS sockets.
func main() {
	url := "https://example.com"
	if len(os.Args) > 1 {
		url = os.Args[1]
	}
	c := &http.Client{Timeout: 30 * time.Second}
	start := time.Now()
	resp, err := c.Get(url)
	if err != nil {
		fmt.Println("error:", err)
		os.Exit(1)
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(resp.Body)
	fmt.Printf("%s -> %s, %d bytes in %v\n", url, resp.Status, len(body), time.Since(start).Round(time.Millisecond))
	s := string(body)
	if i := strings.Index(s, "<title>"); i >= 0 {
		if j := strings.Index(s[i:], "</title>"); j > 0 {
			fmt.Println("title:", s[i+7:i+j])
		}
	} else if len(s) < 200 {
		fmt.Println("body:", strings.TrimSpace(s))
	}
}
